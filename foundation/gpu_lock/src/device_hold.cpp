#include "lock_file.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/platform/thread.h>
#include <core/time/time.h>
#include <foundation/gpu_lock/device_hold.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>

namespace engine::gpu_lock {

namespace {

namespace fs = std::filesystem;

// This process's hold: one per process however many devices share it. Allocated once and never
// destroyed, so a device that outlives static destruction (a static `gfx::Device`) still finds
// it; `release_at_exit` is what lets the lock go when the process ends normally.
struct ProcessHold {
  std::mutex mutex;
  std::condition_variable wake;
  u32 devices = 0;
  HoldMode mode = HoldMode::Off;
  HoldConfig config;  // as the first device gave it

  // Taken: the file this process wrote.
  std::string path;
  std::string started;
  i64 expires_s = 0;
  i64 taken_ms = 0;   // wall clock, for the hold log
  i64 waited_ms = 0;  // how long the first device waited for it
  // Every hold this process has taken, summed: what a deadline that moves with the holds moves by
  // (HoldConfig::deadline_moves_with_holds, T171).
  i64 held_total_ms = 0;
  bool set_holder_env = false;
  std::string previous_holder;  // ENGINE_GPU_LOCK_HOLDER before this hold set it

  // Parents: who holds it for this process.
  u64 parent_pid = 0;

  // A holder that ends gives the card back (lock_file.h, T387). `mark` is this process's own: made
  // before its first try at the lock, named in the lock it writes, let go at its release or when
  // an ask ends without the lock. `parent_mark` is the parent's, joined while the mode is Parents,
  // so that it stays held for as long as this process uses the card on a hold that may outlive
  // the parent. Two handles and not one, so that a try at taking the lock over never lets go of
  // the parent's mark before the try has succeeded. Both empty when config.alive is off.
  detail::MarkHandle mark;
  detail::MarkHandle parent_mark;
  // This ask's try at making the mark failed (a file system that keeps no sharing modes): not made
  // again at every look of a wait that may last half an hour.
  bool mark_refused = false;
  // The hold's `alive`, for release_for_exit to read without the mutex: with it off that call is
  // nothing, and the lock is left for its lease as it always was.
  std::atomic<bool> releases_for_exit{false};

  std::thread keeper;
  bool keeper_running = false;
  bool stop = false;
  bool exit_handler = false;
};

ProcessHold& process_hold() {
  static ProcessHold* hold = new ProcessHold();  // engine-lint: allow-raw-new a leak on purpose
  return *hold;
}

i64 wall_ms() { return time::wall_unix_ms(); }

std::string file_name(const std::string& path) {
  const usize slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The CTest test's name as a purpose carries it; empty outside one. It comes from the environment,
// so it may hold anything: bounded, and every byte but a printing ASCII character made `_`, since a
// purpose is one line in every tool's output, and tools/test-costs.ps1 reads the name as one word.
std::string test_name() {
  constexpr usize k_max_test_name = 80;
  std::string name = detail::environment(k_env_test_name);
  if (name.size() > k_max_test_name) name.resize(k_max_test_name);
  for (char& c : name) {
    if (c <= ' ' || c > '~') c = '_';
  }
  return name;
}

std::string default_purpose() {
  const std::string test = test_name();
  const std::string of_test = test.empty() ? std::string() : ", test " + test;
  const std::string exe = detail::executable_path();
  if (exe.empty()) return "gpu device" + of_test;
  const usize slash = exe.find_last_of('/');
  if (slash == std::string::npos) return "gpu device: " + exe + of_test;
  return "gpu device: " + exe.substr(slash + 1) + " in " + exe.substr(0, slash) + of_test;
}

std::string holder_text(const State& seen) {
  if (!seen.present) return "nobody";
  if (!seen.readable) return "a lock file that is being written";
  return "'" + seen.owner + "' (pid " + std::to_string(seen.pid) + "): " + seen.purpose +
         " (until " + seen.expires + ")";
}

// The same words for the lock a judgement was made on, which a second read may no longer find.
std::string holder_text(const detail::ParsedLock& lock) {
  return "'" + lock.owner + "' (pid " + std::to_string(lock.pid) + "): " + lock.purpose +
         " (until " + lock.expires + ")";
}

// The protocol's own announcement (GPU-LOCK.md rule 2: say who holds it and why you wait), on
// stderr in the form every implementation prints — the PowerShell tools' "gpu-lock: ...", the
// harness's "bench: ..." — rather than through the log: it has to reach the terminal of a test
// whatever sinks the process installed, and the give-up line has to be out before _Exit.
void say(const HoldConfig& config, const std::string& line) {
  if (config.out == nullptr) return;
  std::fprintf(config.out, "gpu-lock: %s\n", line.c_str());
  std::fflush(config.out);
}

// One JSON line per hold and per give-up in the file ENGINE_GPU_LOCK_LOG names: how a suite's
// holds are counted and timed (docs/experiments/gpu-lock-per-device-2026-09-30.md).
void log_event(const HoldConfig& config, const std::string& lock_path, const char* event,
               i64 held_ms, i64 waited_ms, std::string_view started, const State* holder) {
  if (config.log_path.empty()) return;
  JsonValue line = JsonValue::object();
  line.set("event", event);
  line.set("lock", lock_path);
  line.set("pid", config.self.pid);
  line.set("exe", file_name(detail::executable_path()));
  line.set("purpose", config.purpose);
  line.set("started", started);
  line.set("held_ms", held_ms);
  line.set("waited_ms", waited_ms);
  line.set("end_unix_ms", wall_ms());
  if (holder != nullptr && holder->readable) {
    line.set("holder_owner", holder->owner);
    line.set("holder_purpose", holder->purpose);
  }
  detail::append_line(config.log_path, write_json(line, JsonWriteOptions{.pretty = false}));
}

std::string body_of(const ProcessHold& h) {
  return detail::lock_body(h.config.self.owner, h.config.purpose, h.config.self.pid, h.started,
                           h.expires_s, h.config.self.host,
                           h.mark.made() ? &h.mark.mark() : nullptr);
}

// Tries once to write the lock in this process's name. Caller holds the mutex.
detail::CreateResult try_take(ProcessHold& h, i64 now_s) {
  // The mark before the lock, so that no lock is ever seen naming a mark its writer does not hold
  // yet. Made once for an ask and kept across its tries; whoever ends the ask without the lock
  // lets it go (DeviceHold::acquire, the give-up, the keeper).
  if (h.config.alive && !h.mark.made() && !h.mark_refused) {
    h.mark_refused = !h.mark.make(h.path, h.config.self.pid);
  }
  h.started = format_iso8601_utc(now_s);
  h.expires_s = now_s + std::max<i64>(h.config.lease_s, 1);
  const detail::CreateResult result = detail::create_exclusive(h.path, body_of(h));
  if (result != detail::CreateResult::Created) return result;
  h.mode = HoldMode::Taken;
  h.taken_ms = wall_ms();
  detail::arm_signal_release(h.path, h.expires_s);
  return result;
}

// Whether the file at h.path is still the one this hold wrote.
bool still_ours(const ProcessHold& h) {
  std::string text;
  bool exists = false;
  if (!detail::read_text(h.path, text, exists)) return false;
  const detail::ParsedLock lock = detail::parse_lock(text);
  return lock.readable && lock.owner == h.config.self.owner && lock.pid == h.config.self.pid &&
         lock.started == h.started;
}

// Parents: joins the mark the parent's lock names, if it names one and this process has not
// joined that one already. A parent that dies while this process still has a device then leaves a
// mark somebody holds, so no waiter calls the hold ended while the card is in use under it: the
// lease decides, as it did before there were marks. Looked at again at every wake of the keeper:
// a join can fail, and a parent that let its lock go and took it again names a new mark (until
// the next wake this process holds the old one only; gpu_lock.md, "A holder that ends gives the
// card back", says what that leaves open).
// A lock that cannot be read, or is not the parent's, changes nothing here: what is held stays
// held until the hold ends or the lock is taken over. Caller holds the mutex.
void join_parent(ProcessHold& h) {
  if (!h.config.alive) return;
  std::string text;
  bool exists = false;
  if (!detail::read_text(h.path, text, exists)) return;
  const detail::ParsedLock lock = detail::parse_lock(text);
  if (!lock.readable || lock.pid != h.parent_pid || lock.owner != h.config.self.owner) return;
  if (h.parent_mark.joined() && h.parent_mark.mark().name == lock.alive) return;
  (void)h.parent_mark.join(h.path, lock);
}

// Keeps a Taken lease alive, or watches a parent's hold and takes over when it goes. Runs with
// the mutex held except while it sleeps; `stop` ends it at once.
void keeper_main() {
  ProcessHold& h = process_hold();
  (void)platform::set_current_thread_name("gpu-lock keeper");
  std::unique_lock<std::mutex> guard(h.mutex);
  bool warned = false;
  for (;;) {
    const auto interval = std::chrono::seconds(std::max<i64>(h.config.refresh_s, 1));
    if (h.wake.wait_for(guard, interval, [&] { return h.stop; })) return;
    const i64 now_s = detail::now_unix_s();
    if (h.mode == HoldMode::Taken) {
      if (!still_ours(h)) {
        // Only a holder that stalled for a whole lease gets here: somebody broke it as expired.
        if (!warned) {
          const State seen = read(h.path, h.config.self, now_s);
          say(h.config, "the lock this process held for its GPU device is no longer its own (" +
                            holder_text(seen) + "); carrying on without it");
          warned = true;
        }
        continue;
      }
      // The mark this hold's lock names, asked about as a waiter asks: closed by a bug elsewhere in
      // this process, it would say that this process is gone. Its name goes at once, and the body
      // written next names none, so from here the lease alone speaks for this hold.
      if (h.mark.made() && !h.mark.still_held()) {
        h.mark.abandon();
        say(h.config,
            "the mark this process kept open beside its GPU lock was closed by something "
            "else; the lock names none from here on, and its lease decides");
      }
      h.expires_s = now_s + std::max<i64>(h.config.lease_s, 1);
      if (detail::replace_atomically(h.path, body_of(h))) detail::update_signal_expiry(h.expires_s);
      continue;
    }
    if (h.mode != HoldMode::Parents) return;
    const State seen = read(h.path, h.config.self, now_s);
    if (seen.present && seen.readable && seen.pid == h.parent_pid &&
        seen.owner == h.config.self.owner && !seen.expired) {
      join_parent(h);  // a join that failed at the start is tried again
      continue;        // the parent still holds it for us
    }
    // The parent's hold is gone while this process still has a device: it died (its lease ran
    // out) or it released first. Take the lock in this process's own name if nobody else has it.
    std::string text;
    bool exists = false;
    const bool got = detail::read_text(h.path, text, exists);
    if (exists && got && seen.expired && seen.owner != "marc")
      (void)detail::break_stale(h.path, text);
    h.mark_refused = false;
    if (try_take(h, now_s) == detail::CreateResult::Created) {
      say(h.config, "took the GPU lock over from pid " + std::to_string(h.parent_pid) +
                        ", which held it for this process and let it go while this process "
                        "still has a GPU device");
      h.parent_pid = 0;
      h.parent_mark.release();  // this process's own lock, and its own mark, stand now
      continue;
    }
    // Not taken: the mark made for the try names nothing; made again at the next try. The
    // parent's stays joined — this can be one unreadable look at a lock a live parent still holds.
    h.mark.release();
    if (!warned) {
      const State now_seen = read(h.path, h.config.self, now_s);
      say(h.config, "the GPU lock pid " + std::to_string(h.parent_pid) +
                        " held for this process is gone, and " + holder_text(now_seen) +
                        " has it now; carrying on without it");
      warned = true;
    }
  }
}

void start_keeper(ProcessHold& h) {
  h.stop = false;
  h.keeper = std::thread(keeper_main);
  h.keeper_running = true;
}

// Stops the keeper and lets the lock go if this process wrote it. Caller holds `guard`, which is
// released while the keeper is joined (the keeper needs the mutex to see `stop`).
void end_hold(ProcessHold& h, std::unique_lock<std::mutex>& guard) {
  if (h.keeper_running) {
    h.stop = true;
    guard.unlock();
    h.wake.notify_all();
    h.keeper.join();
    guard.lock();
    h.keeper_running = false;
    h.stop = false;
  }
  if (h.mode == HoldMode::Taken) {
    detail::disarm_signal_release();
    // The mark before the lock: its name is removed while this process still holds it, so a
    // waiter that read the lock a moment ago finds no mark and concludes nothing. Lock first, and
    // the same waiter could find the mark at its name with nobody holding it — a release read as
    // a death — and move aside whatever lock stands at the path by then.
    h.mark.release();
    if (still_ours(h)) (void)detail::remove_file(h.path);
    const i64 held_ms = wall_ms() - h.taken_ms;
    h.held_total_ms += std::max<i64>(held_ms, 0);
    log_event(h.config, h.path, "hold", held_ms, h.waited_ms, h.started, nullptr);
  }
  if (h.set_holder_env) {
    detail::set_environment(k_env_holder, h.previous_holder);
    h.set_holder_env = false;
  }
  h.mark.release();         // one made for a take-over that did not happen
  h.parent_mark.release();  // the parent's: this process is off the card
  h.mode = HoldMode::Off;
  h.parent_pid = 0;
  h.waited_ms = 0;
}

// Lets the lock go for a process that is ending, whatever devices are still open.
void release_now(ProcessHold& h) noexcept {
  // Bounded: a thread that is still waiting for the lock with the mutex held while the process
  // exits must not hang the exit. The lease lets the lock go if this gives up.
  std::unique_lock<std::mutex> guard(h.mutex, std::try_to_lock);
  for (int attempt = 0; !guard.owns_lock() && attempt < 200; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    (void)guard.try_lock();
  }
  if (!guard.owns_lock() || h.devices == 0) return;
  // Devices still open at exit (leaked, or static and not destroyed yet): the process is done
  // with the GPU either way. A later release() finds no devices and does nothing.
  h.devices = 0;
  end_hold(h, guard);
}

// What lets the lock go when the process ends normally with a device still open.
void release_at_exit() { release_now(process_hold()); }

// The first device's acquisition: take the lock, find it held for this process, or wait.
// Caller holds the mutex; the wait sleeps with it held, which only delays another thread's
// first device, and that one would have waited for the lock anyway.
HoldMode establish(ProcessHold& h, const HoldConfig& config) {
  h.config = config;
  if (h.config.purpose.empty()) h.config.purpose = default_purpose();
  h.path = h.config.path.empty() ? default_path() : h.config.path;
  h.mark_refused = false;
  h.releases_for_exit.store(h.config.alive);
  if (!h.exit_handler) {
    std::atexit(release_at_exit);
    h.exit_handler = true;
  }
  if (!h.config.enabled) return HoldMode::Off;

  const fs::path parent = fs::path(h.path).parent_path();
  std::error_code ec;
  if (!parent.empty() && !fs::is_directory(parent, ec)) return HoldMode::NoDirectory;

  const i64 began_ms = wall_ms();
  // **The deadline is the queue's, not the work's** (T171; gpu_lock.md, "How a hold works"): the
  // test's start plus its queue budget, moved by the time this process has held the card since.
  // Without it a test whose own holds run past the budget — the Titan Xp's renderer parts, 1,500
  // to 1,900 s alone — gives up at its first wait after it, behind anyone at all.
  i64 deadline_s = h.config.wait_until_unix_s;
  if (deadline_s != 0 && h.config.deadline_moves_with_holds) deadline_s += h.held_total_ms / 1000;
  // Held for this process already — by this process through another path, or by the ancestor
  // ENGINE_GPU_LOCK_HOLDER names: used as it is, and no place in the line is taken for it, so a
  // holder's child is never counted among the waiters behind its own parent.
  auto held_for_us = [&h](const State& seen) {
    if (seen.mine && seen.pid == h.config.self.pid) return HoldMode::InProcess;
    if (seen.mine && !seen.expired) {
      h.parent_pid = seen.pid;
      h.mode = HoldMode::Parents;
      join_parent(h);
      start_keeper(h);
      return HoldMode::Parents;
    }
    return HoldMode::Off;
  };
  if (const HoldMode found = held_for_us(read(h.path, h.config.self, detail::now_unix_s()));
      found != HoldMode::Off) {
    return found;
  }
  // The lock file only from the head of the line (gpu_lock.h, "the line"). With nobody waiting
  // the first try needs no ticket — which is every hold of a suite that has the GPU to itself —
  // and once that has failed, or somebody is waiting, a place is taken and kept. Without a
  // ticket — the line's directory cannot be written — this asks as the protocol always did.
  detail::Ticket ticket;
  bool asked = false;
  auto take_a_place = [&] {
    (void)ticket.enter(h.path, h.config.self, h.config.purpose, h.config.lease_s,
                       h.config.ticket_lease_s);
    asked = true;
  };
  std::string announced;
  bool said = false;
  i64 unsettled_since_ms = 0;
  for (;;) {
    if (!asked && !detail::line_is_empty(h.path, h.config.ticket_lease_s)) take_a_place();
    const detail::LinePlace place = ticket.look();
    const bool head = place.ahead == 0;
    const i64 now_s = detail::now_unix_s();
    if (head) {
      const detail::CreateResult created = try_take(h, now_s);
      if (created == detail::CreateResult::Failed) return HoldMode::Error;
      if (created == detail::CreateResult::Created) {
        ticket.leave();
        h.waited_ms = wall_ms() - began_ms;
        if (said) {
          say(h.config, "taken after " + std::to_string(h.waited_ms / 1000) + " s");
        }
        // Children started while this lasts find the lock held for them (the header's
        // "Children").
        h.previous_holder = detail::environment(k_env_holder);
        detail::set_environment(k_env_holder, std::to_string(h.config.self.pid));
        h.set_holder_env = true;
        start_keeper(h);
        return HoldMode::Taken;
      }
    }
    if (!asked) {  // not this process's at the first try: take a place, then look again
      take_a_place();
      continue;
    }
    std::string text;
    bool exists = false;
    const bool got = detail::read_text(h.path, text, exists);
    if (!exists && head) continue;  // released between the attempt and the look
    const State seen = read(h.path, h.config.self, now_s);
    if (const HoldMode found = held_for_us(seen); found != HoldMode::Off) return found;
    // Only the head of the line breaks: the lock it frees is the head's to take. Two reasons to:
    // the lease ran out, as always; or the holder's process is gone (T387) — judged from the very
    // bytes the break will compare (`text`, not the second read behind `seen`), so a lock that
    // changed hands in between is put back by the verified break, as it is for an expired one.
    // `Unknown` is not a reason: where the waiter cannot be sure, the lease decides.
    if (head && got) {
      const detail::ParsedLock named = detail::parse_lock(text);
      const bool ended = h.config.alive && !seen.expired &&
                         detail::judge_holder(h.path, named, h.config.self) == HolderLife::Ended;
      if ((seen.expired || ended) && seen.owner != "marc" && named.owner != "marc") {
        say(h.config, (ended ? "breaking the GPU lock of a holder whose process has ended, "
                             : "breaking an expired GPU lock held by ") +
                          (ended ? holder_text(named) : holder_text(seen)));
        if (detail::break_stale(h.path, text)) {
          // The mark the broken lock named, if nobody holds it (a stalled holder's, or one a
          // child still holds, stays). Not with `alive` off: that is the lock as it was.
          if (h.config.alive) detail::remove_mark_of(h.path, named);
          continue;
        }
      }
    }

    const std::string where = detail::describe_place(place, wall_ms());
    if (deadline_s == 0) deadline_s = now_s + k_default_wait_s;
    if (now_s >= deadline_s) {
      ticket.leave();
      h.mark.release();  // made for the tries; this ask ends without the lock
      h.waited_ms = wall_ms() - began_ms;
      log_event(h.config, h.path, "gave_up", 0, h.waited_ms, "", &seen);
      // 75, unless this process has already seen something fail (process.h; roadmap T423).
      const i32 code = h.config.exit_on_give_up ? platform::gave_up_exit_code() : k_exit_gave_up;
      // While everything this process has open is still open (process.h; ADR-0093).
      if (h.config.exit_on_give_up && code == k_exit_gave_up) platform::say_it_gave_up();
      say(h.config, "gave up waiting for the GPU lock after " + std::to_string(h.waited_ms / 1000) +
                        " s; it is held by " + holder_text(seen) +
                        (where.empty() ? std::string() : ", and this process was " + where) +
                        ". Exit " + std::to_string(code) +
                        (code == k_exit_gave_up
                             ? ": nothing ran on the GPU; run this again when the lock is free"
                             : ": something had failed in this process before the wait ran out"));
      if (h.config.exit_on_give_up) {
        std::fflush(nullptr);
        std::_Exit(code);
      }
      return HoldMode::GaveUp;
    }
    // Once per holder, not once per look, and with the place this process has at that moment. A
    // lock that is free or mid-write is the instant between two holders nearly every time it is
    // seen, so it is said only once it has lasted two seconds: a head of the line that died and
    // has not yet run out its ticket, or a file left half-written.
    const bool settled = seen.present && seen.readable;
    const std::string holder =
        settled ? seen.owner + "\n" + seen.purpose + "\n" + std::to_string(seen.pid)
                : std::string();
    if (settled) {
      unsettled_since_ms = 0;
    } else if (unsettled_since_ms == 0) {
      unsettled_since_ms = wall_ms();
    }
    const bool lingering = !settled && wall_ms() - unsettled_since_ms >= 2000;
    if ((settled || lingering) && (!said || holder != announced)) {
      say(h.config, "waiting for the GPU lock, held by " + holder_text(seen) +
                        (where.empty() ? std::string() : "; this process is " + where) +
                        "; gives up at " + format_iso8601_utc(deadline_s));
      announced = holder;
      said = true;
    }
    // Every waiter looks every look_ms, the head included: a lock that is released is taken by
    // the head within one look, a holder that died is broken within one look of its lease
    // running out, and a waiter that became the head knows it before the hold in front of it is
    // likely to have ended. poll_s is an upper bound a caller may still set.
    const i64 look_ms =
        std::min<i64>(std::max<i64>(h.config.poll_s, 1) * 1000, std::max<i64>(h.config.look_ms, 1));
    const i64 left_ms = std::max<i64>((deadline_s - now_s) * 1000, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min(look_ms, left_ms)));
  }
}

}  // namespace

const char* to_string(HoldMode mode) noexcept {
  switch (mode) {
    case HoldMode::Off: return "off";
    case HoldMode::Taken: return "taken";
    case HoldMode::Parents: return "parents";
    case HoldMode::InProcess: return "in-process";
    case HoldMode::NoDirectory: return "no-directory";
    case HoldMode::GaveUp: return "gave-up";
    case HoldMode::Error: return "error";
  }
  return "unknown";
}

HoldConfig hold_config_from_environment() {
  HoldConfig config;
  config.enabled = detail::environment(k_env_on_device) == "1";
  config.path = default_path();
  config.self = current_identity();
  config.log_path = detail::environment(k_env_log);
  const std::string until = detail::environment(k_env_wait_until);
  i64 value = 0;
  bool digits = !until.empty();
  for (const char c : until) {
    if (c < '0' || c > '9') {
      digits = false;
      break;
    }
    value = value * 10 + (c - '0');
  }
  config.wait_until_unix_s = digits ? value : 0;
  config.deadline_moves_with_holds = true;
  config.alive = detail::environment(k_env_alive) == "1";
  return config;
}

HoldMode DeviceHold::acquire() {
  // The environment is read only for a first device: later ones join the hold as it is.
  {
    ProcessHold& h = process_hold();
    std::unique_lock<std::mutex> guard(h.mutex);
    if (counted_) return h.mode;
    if (h.devices > 0) {
      ++h.devices;
      counted_ = true;
      return h.mode;
    }
  }
  return acquire(hold_config_from_environment());
}

HoldMode DeviceHold::acquire(const HoldConfig& config) {
  ProcessHold& h = process_hold();
  std::unique_lock<std::mutex> guard(h.mutex);
  if (counted_) return h.mode;
  if (h.devices > 0) {
    ++h.devices;
    counted_ = true;
    return h.mode;
  }
  const HoldMode mode = establish(h, config);
  // A mark made for a try that did not end with this process's own lock names nothing: let go.
  // (Parents made none, or made one for a try before it found the parent's hold.)
  if (mode != HoldMode::Taken) h.mark.release();
  if (mode == HoldMode::GaveUp) {
    h.mode = HoldMode::Off;
    return mode;
  }
  if (mode == HoldMode::Error) say(h.config, "cannot write " + h.path + "; running without it");
  h.mode = mode;
  h.devices = 1;
  counted_ = true;
  return mode;
}

void DeviceHold::release() noexcept {
  if (!counted_) return;
  counted_ = false;
  ProcessHold& h = process_hold();
  std::unique_lock<std::mutex> guard(h.mutex);
  if (h.devices == 0) return;  // released at exit already
  if (--h.devices > 0) return;
  end_hold(h, guard);
}

void release_for_exit() noexcept {
  ProcessHold& h = process_hold();
  if (h.releases_for_exit.load()) release_now(h);
}

bool detail::stray_close_of_the_holds_mark_for_test(bool past_the_protection) noexcept {
  ProcessHold& h = process_hold();
  std::lock_guard<std::mutex> guard(h.mutex);
  return h.mark.stray_close_for_test(past_the_protection);
}

void note_device_open() {
  const std::string value = detail::environment(k_env_test_devices);
  if (value.empty() || value == "report") return;
  const std::string exe = file_name(detail::executable_path());
  if (value == "forbidden") {
    std::fprintf(stderr,
                 "engine-test: %s opened a GPU device in a test that is not labelled gpu; declare "
                 "the test's device (DEVICE_FILES) or drop NO_DEVICE (docs/ci/what-to-run.md, "
                 "\"Tests that open no device\")\n",
                 exe.empty() ? "a process" : exe.c_str());
    std::fflush(stderr);
    std::_Exit(k_exit_device_unlabelled);
  }
  // One line a process is enough: the test main asks only whether the file exists.
  static std::once_flag noted;
  std::call_once(noted, [&] { detail::append_line(value, exe.empty() ? "?" : exe); });
}

HoldStatus hold_status() {
  ProcessHold& h = process_hold();
  std::lock_guard<std::mutex> guard(h.mutex);
  HoldStatus status;
  status.devices = h.devices;
  status.mode = h.devices > 0 ? h.mode : HoldMode::Off;
  status.keeper_running = h.keeper_running;
  status.parent_pid = h.parent_pid;
  return status;
}

}  // namespace engine::gpu_lock
