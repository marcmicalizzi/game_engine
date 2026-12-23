#include <core/base/assert.h>
#include <core/json/json.h>
#include <core/json/json_format.h>
#include <core/log/log.h>
#include <foundation/input/input_log.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#include <share.h>
#endif

namespace engine::input {

ENGINE_LOG_CATEGORY_DEFINE(log_input, "input.log");

namespace {

// **The value a line carries** (T216's review, L6): a finite float as it is; a NaN as 0, and an
// infinity as the largest float of its sign — the loader refuses `null` and anything past a
// float's range, so a non-finite value written as it is would make the whole log unloadable. The
// save and the journal both write it through this, so the two spell every value alike.
f64 line_value(f32 value) noexcept {
  if (std::isnan(value)) return 0.0;
  if (std::isinf(value))
    return static_cast<f64>(value > 0.0f ? std::numeric_limits<f32>::max()
                                         : -std::numeric_limits<f32>::max());
  return static_cast<f64>(value);
}

// One event per line as [tick, source, code, value, device]: the tick sorts first, and an
// array costs a fifth of what the same fields cost as an object in a log of a million events.
JsonValue event_to_json(const RawEvent& event) {
  JsonValue::Array row;
  row.push_back(JsonValue(event.tick.value));
  row.push_back(JsonValue(source_name(event.source)));
  row.push_back(JsonValue(static_cast<u64>(event.code)));
  row.push_back(JsonValue(line_value(event.value)));
  row.push_back(JsonValue(static_cast<u64>(event.device)));
  return JsonValue(std::move(row));
}

bool event_from_json(const JsonValue& row, RawEvent& out, std::string* error) {
  if (!row.is_array() || row.size() != 5) {
    if (error != nullptr) *error = "input log: an event line is an array of five values";
    return false;
  }
  u64 tick = 0;
  std::string_view source;
  u64 code = 0;
  f64 value = 0.0;
  u64 device = 0;
  if (!row[0].get_u64(tick) || !row[1].get_string(source) || !row[2].get_u64(code) ||
      !row[3].get_f64(value) || !row[4].get_u64(device)) {
    if (error != nullptr) *error = "input log: an event field has the wrong type";
    return false;
  }
  if (!source_from_name(source, out.source)) {
    if (error != nullptr) *error = "input log: unknown source '" + std::string(source) + "'";
    return false;
  }
  if (code > 0xFFFFFFFFull || device > 0xFFFFFFFFull) {
    if (error != nullptr) *error = "input log: a code or device does not fit in 32 bits";
    return false;
  }
  // **A value past a 32-bit float's range is refused** (T190, as `json_reflect`'s `f32_of` since
  // T187): the cast of a double past FLT_MAX is undefined behaviour, in practice an infinity an
  // axis would then hand to every action bound to it. The parser refuses a non-finite double, so
  // the range is the one check; within it the cast rounds as it always did, so every recording
  // replays to the same bits.
  constexpr f64 k_max_value = static_cast<f64>(std::numeric_limits<f32>::max());
  if (!(value >= -k_max_value && value <= k_max_value)) {
    if (error != nullptr)
      *error = "input log: an event value is past a 32-bit float's range (about 3.4e38)";
    return false;
  }
  out.tick = SimTick{tick};
  out.code = static_cast<u32>(code);
  out.value = static_cast<f32>(value);
  out.device = static_cast<u32>(device);
  return true;
}

// A stack buffer as the canonical writer's sink (json_format.h): `fits` goes false, and nothing
// more is taken, once a line would pass it.
struct LineSink {
  char* at;
  usize left;
  bool fits = true;
  void append(const char* p, usize n) noexcept {
    if (n > left) {
      fits = false;
      return;
    }
    std::memcpy(at, p, n);
    at += n;
    left -= n;
  }
  void put(char c) noexcept { append(&c, 1); }
};

// **An outside write's line** (T316): `{"outside":[<tick>,<kind>,[<value>,...]]}` and a newline,
// into any sink, so `save` and the journal write it through one function and spell it alike. The
// integers by `std::to_chars` and each value by the canonical writer's own spelling
// (`json_format::number`): the shortest decimal that reads back to the same double, so the bits
// survive the text, a zero keeps its sign, and no C locale changes a decimal point. The entry is
// valid (`outside_write_valid`), so no value is written `null`.
// The longest line: 14 bytes of key, a 20-digit tick, a 10-digit kind, twelve values of at most
// 24 characters, their commas and the brackets, under 360.
inline constexpr usize k_outside_line_bytes = 384;
template <class Sink>
void outside_line(Sink& out, const OutsideWrite& write) {
  out.append("{\"outside\":[", 12);
  json_format::integer(out, write.tick.value);
  out.put(',');
  json_format::integer(out, write.kind);
  out.append(",[", 2);
  for (u32 i = 0; i < write.count; ++i) {
    if (i > 0) out.put(',');
    (void)json_format::number(out, write.values[i]);
  }
  out.append("]]}\n", 4);
}

// The entry of an `{"outside":[tick,kind,[values]]}` line; `body` is the key's value.
bool outside_from_json(const JsonValue& body, OutsideWrite& out, std::string* error) {
  if (!body.is_array() || body.size() != 3 || !body[2].is_array()) {
    if (error != nullptr)
      *error =
          "input log: an outside write is [tick, kind, [values]]; a field is missing or of "
          "the wrong type";
    return false;
  }
  u64 tick = 0;
  u64 kind = 0;
  if (!body[0].get_u64(tick) || !body[1].get_u64(kind)) {
    if (error != nullptr)
      *error = "input log: an outside write's tick or kind is not a whole number";
    return false;
  }
  if (kind > 0xFFFFFFFFull) {
    if (error != nullptr) *error = "input log: an outside write's kind does not fit in 32 bits";
    return false;
  }
  const JsonValue& values = body[2];
  if (values.size() > k_outside_write_values) {
    if (error != nullptr) {
      *error = "input log: an outside write holds " + std::to_string(values.size()) +
               " values; at most " + std::to_string(k_outside_write_values) + " fit one entry";
    }
    return false;
  }
  out = OutsideWrite{};
  out.tick = SimTick{tick};
  out.kind = static_cast<u32>(kind);
  out.count = static_cast<u32>(values.size());
  for (u32 i = 0; i < out.count; ++i) {
    // The parser refuses a number past a double's range, so this is `null`, a string, or the
    // like; the test for a finite value stands for a parser that one day lets one through.
    if (!values[i].get_f64(out.values[i]) || !std::isfinite(out.values[i])) {
      if (error != nullptr) *error = "input log: an outside write's value is not a finite number";
      return false;
    }
  }
  return true;
}

}  // namespace

bool outside_write_valid(const OutsideWrite& write) noexcept {
  if (write.count > k_outside_write_values) return false;
  for (u32 i = 0; i < write.count; ++i) {
    if (!std::isfinite(write.values[i])) return false;
  }
  return true;
}

void InputLog::record(const RawEvent& event) {
  ENGINE_ASSERT(events_.empty() || events_.back().tick <= event.tick,
                "input::InputLog::record: ticks must not go backwards");
  events_.push_back(event);
}

bool InputLog::record_outside(const OutsideWrite& write) {
  ENGINE_ASSERT(outside_.empty() || outside_.back().tick <= write.tick,
                "input::InputLog::record_outside: ticks must not go backwards");
  if (!outside_write_valid(write)) return false;
  OutsideWrite kept{};
  kept.tick = write.tick;
  kept.kind = write.kind;
  kept.count = write.count;
  for (u32 i = 0; i < write.count; ++i)
    kept.values[i] = write.values[i];
  outside_.push_back(kept);
  return true;
}

void InputLog::clear() noexcept {
  events_.clear();
  outside_.clear();
}

// A load that fails leaves nothing of the file behind: not its events, and not the map hash or
// session its header got as far as setting.
void InputLog::forget() noexcept {
  events_.clear();
  outside_.clear();
  map_hash_ = 0;
  session_ = JsonValue();
  through_ = SimTick{0};
  has_through_ = false;
  dropped_ = DroppedTail{};
}

SimTick InputLog::first_tick() const noexcept {
  if (events_.empty()) return outside_.empty() ? SimTick{1} : outside_.front().tick;
  if (outside_.empty() || events_.front().tick <= outside_.front().tick)
    return events_.front().tick;
  return outside_.front().tick;
}

SimTick InputLog::last_tick() const noexcept {
  if (events_.empty()) return outside_.empty() ? SimTick{0} : outside_.back().tick;
  if (outside_.empty() || outside_.back().tick <= events_.back().tick) return events_.back().tick;
  return outside_.back().tick;
}

namespace {

JsonValue header_json(u64 map_hash, const JsonValue& session, u32 version, bool journal_key) {
  JsonValue header = JsonValue::object();
  header.set("type", k_log_type);
  header.set("version", static_cast<u64>(version));
  header.set("map", map_hash);
  JsonValue::Array columns;
  columns.push_back(JsonValue("tick"));
  columns.push_back(JsonValue("source"));
  columns.push_back(JsonValue("code"));
  columns.push_back(JsonValue("value"));
  columns.push_back(JsonValue("device"));
  header.set("columns", JsonValue(std::move(columns)));
  // Only when there is one, so a log recorded without a session is the bytes it always was.
  if (!session.is_null()) header.set("session", session);
  // Version 3's journal says so (T316); a version-2 journal is one by its version and a whole
  // save writes no key, so both are the bytes they always were.
  if (journal_key) header.set("journal", true);
  return header;
}

}  // namespace

io::Status InputLog::save(std::string_view native_path) const {
  const JsonWriteOptions compact{.pretty = false};
  // A log that holds an outside write says version 3, so a build from before them refuses it by
  // its version; a log with none is version 1 and the bytes it always was (T316).
  const u32 version = outside_.empty() ? k_saved_log_version : k_outside_write_log_version;
  std::string text = write_json(header_json(map_hash_, session_, version, false), compact);
  text.push_back('\n');
  json_format::StringSink sink{text};
  u32 next_outside = 0;
  for (const RawEvent& event : events_) {
    // A tick's outside writes before its events.
    while (next_outside < outside_.size() && outside_[next_outside].tick <= event.tick)
      outside_line(sink, outside_[next_outside++]);
    text += write_json(event_to_json(event), compact);
    text.push_back('\n');
  }
  while (next_outside < outside_.size())
    outside_line(sink, outside_[next_outside++]);
  return io::write_file_atomic(native_path, text);
}

io::Status InputLog::load(std::string_view native_path, std::string* error) {
  clear();
  map_hash_ = 0;
  session_ = JsonValue();
  through_ = SimTick{0};
  has_through_ = false;
  dropped_ = DroppedTail{};
  u64 version = 0;
  std::string text;
  const io::Status status = io::read_file(native_path, text);
  if (status != io::Status::Ok) {
    if (error != nullptr) {
      *error = std::string("input log: cannot read '") + std::string(native_path) +
               "': " + io::status_name(status);
    }
    return status;
  }

  bool have_header = false;
  usize begin = 0;
  // A journal's (version 2) last whole through line: the events read by then and the byte after
  // it. Everything past it is a tail the session had not vouched for (T216's review, M1).
  u32 kept_events = 0;
  u32 kept_outside = 0;
  usize kept_bytes = 0;
  bool torn = false;
  // Version 2 is a journal by its version; version 3 says so in its header (T316).
  bool is_journal = false;
  // The tick of the last event or outside write read, and of the first: the file is in tick order
  // over both kinds of line, and the span a replay walks is over both.
  bool have_tick = false;
  u64 first_line_tick = 0;
  u64 last_line_tick = 0;
  while (begin <= text.size()) {
    usize end = text.find('\n', begin);
    const bool terminated = end != std::string::npos;
    if (!terminated) end = text.size();
    std::string_view line(text.data() + begin, end - begin);
    begin = end + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.remove_suffix(1);
    if (line.empty()) continue;
    // A journal writes every line whole with its newline, so an unterminated last line is one a
    // process ended in the middle of: never parsed, so a number cut short is never read as a
    // smaller one.
    const bool journal = have_header && is_journal;
    if (journal && !terminated) {
      torn = true;
      break;
    }

    JsonValue value;
    if (const JsonParseResult parsed = parse_json(line, value); !parsed.ok) {
      // A journal's last line that does not parse, with nothing after it, is the same cut.
      // Anything else that does not parse is a broken file, refused as it always was.
      if (journal &&
          (begin >= text.size() || text.find_first_not_of(" \r\n", begin) == std::string::npos)) {
        torn = true;
        break;
      }
      if (error != nullptr) *error = std::string("input log: ") + parsed.message;
      forget();
      return io::Status::IoError;
    }
    if (!have_header) {
      std::string_view type;
      const JsonValue* type_value = value.find("type");
      if (!value.is_object() || type_value == nullptr || !type_value->get_string(type) ||
          type != k_log_type) {
        if (error != nullptr) *error = "input log: the first line is not an input log header";
        forget();
        return io::Status::IoError;
      }
      const JsonValue* version_value = value.find("version");
      if (version_value == nullptr || !version_value->get_u64(version) || version > k_log_version) {
        if (error != nullptr) {
          *error = "input log: version " + std::to_string(version) + " is newer than " +
                   std::to_string(k_log_version);
        }
        forget();
        return io::Status::IoError;
      }
      const JsonValue* map_value = value.find("map");
      if (map_value == nullptr || !map_value->get_u64(map_hash_)) {
        if (error != nullptr) *error = "input log: the header has no action map hash";
        forget();
        return io::Status::IoError;
      }
      if (const JsonValue* session = value.find("session"); session != nullptr) {
        if (!session->is_object()) {
          if (error != nullptr) *error = "input log: the header's session is not an object";
          forget();
          return io::Status::IoError;
        }
        session_ = *session;
      }
      is_journal = version == k_journal_log_version;
      if (version >= k_outside_write_log_version) {
        if (const JsonValue* key = value.find("journal"); key != nullptr) {
          if (!key->is_bool()) {
            if (error != nullptr) *error = "input log: the header's journal is not true or false";
            forget();
            return io::Status::IoError;
          }
          is_journal = key->as_bool();
        }
      }
      have_header = true;
      kept_bytes = begin < text.size() ? begin : text.size();
      continue;
    }
    // A journal's through line (version 2, T216): the tick its recorder had reached. Never
    // backwards, and never before an event already read.
    if (value.is_object()) {
      // An outside write (version 3, T316): stored and handed back, never read.
      if (const JsonValue* body = value.find("outside"); body != nullptr && value.size() == 1) {
        if (version < k_outside_write_log_version) {
          if (error != nullptr) {
            *error = "input log: an outside write in a version-" + std::to_string(version) +
                     " log; version " + std::to_string(k_outside_write_log_version) +
                     " is the first that holds one";
          }
          forget();
          return io::Status::IoError;
        }
        OutsideWrite write;
        if (!outside_from_json(*body, write, error)) {
          forget();
          return io::Status::IoError;
        }
        // Tick order over every line. After an event of its own tick is in order (a journal's
        // append cannot go back to write it earlier); a replay hands it over before that tick's
        // events all the same, and `save` writes it there.
        if ((have_tick && write.tick.value < last_line_tick) ||
            (has_through_ && write.tick.value < through_.value)) {
          if (error != nullptr) *error = "input log: an outside write goes back in time";
          forget();
          return io::Status::IoError;
        }
        if (have_tick && write.tick.value - first_line_tick > k_max_log_tick_span) {
          if (error != nullptr) {
            *error = "input log: an outside write is " +
                     std::to_string(write.tick.value - first_line_tick) +
                     " ticks after the log's first line; at most " +
                     std::to_string(k_max_log_tick_span) + " (seven days at 240 Hz) are replayed";
          }
          forget();
          return io::Status::IoError;
        }
        if (!have_tick) first_line_tick = write.tick.value;
        have_tick = true;
        last_line_tick = write.tick.value;
        outside_.push_back(write);
        continue;
      }
      const JsonValue* through = value.find("through");
      u64 tick = 0;
      if (version < 2 || through == nullptr || value.size() != 1 || !through->get_u64(tick)) {
        if (error != nullptr) *error = "input log: an event line is an array of five values";
        forget();
        return io::Status::IoError;
      }
      if (!is_journal) {
        if (error != nullptr)
          *error =
              "input log: a through line in a version-3 log whose header does not say it is "
              "a journal";
        forget();
        return io::Status::IoError;
      }
      if ((has_through_ && tick < through_.value) || (have_tick && tick < last_line_tick)) {
        if (error != nullptr) *error = "input log: a through line goes back in time";
        forget();
        return io::Status::IoError;
      }
      through_ = SimTick{tick};
      has_through_ = true;
      kept_events = events_.size();
      kept_outside = outside_.size();
      kept_bytes = begin < text.size() ? begin : text.size();
      continue;
    }
    RawEvent event;
    if (!event_from_json(value, event, error)) {
      forget();
      return io::Status::IoError;
    }
    if (have_tick && event.tick.value < last_line_tick) {
      if (error != nullptr) *error = "input log: the events are not in tick order";
      forget();
      return io::Status::IoError;
    }
    // **The span a file can make a replay walk is bounded** (T190): `replay` and `feed_ticks` step
    // every tick from the first to the last, the empty ones included, so two events at ticks 0 and
    // 2^63 made a replay of the log's own range run for ever. The bound is on the span, not on the
    // tick, so a log a long-running world records late in its life still loads. It is measured
    // from the first line of either kind, which without an outside write is the first event.
    if (have_tick && event.tick.value - first_line_tick > k_max_log_tick_span) {
      if (error != nullptr) {
        *error = "input log: the events span " +
                 std::to_string(event.tick.value - first_line_tick) + " ticks; at most " +
                 std::to_string(k_max_log_tick_span) + " (seven days at 240 Hz) are replayed";
      }
      forget();
      return io::Status::IoError;
    }
    if (!have_tick) first_line_tick = event.tick.value;
    have_tick = true;
    last_line_tick = event.tick.value;
    events_.push_back(event);
  }
  if (!have_header) {
    if (error != nullptr) *error = "input log: the file is empty";
    return io::Status::IoError;
  }
  // A journal stops at its last whole through line: a cut line and the events after that line are
  // dropped, said by name, and never replayed (T216's review, M1). A whole save (version 1) has
  // no through lines and keeps every event.
  if (is_journal && (torn || events_.size() > kept_events || outside_.size() > kept_outside)) {
    dropped_.dropped = true;
    dropped_.through = through_;
    dropped_.events = events_.size() - kept_events;
    dropped_.outside = outside_.size() - kept_outside;
    dropped_.bytes = text.size() - kept_bytes;
    events_.resize(kept_events);
    outside_.resize(kept_outside);
    ENGINE_LOG_WARN(log_input, "input log: a journal's torn tail was dropped",
                    log::field("path", native_path), log::field("through", dropped_.through.value),
                    log::field("dropped_events", dropped_.events),
                    log::field("dropped_outside", dropped_.outside),
                    log::field("dropped_bytes", dropped_.bytes));
  }
  return io::Status::Ok;
}

// One loop for both forms: a log with no outside write runs the second with none to hand over.
u32 feed_ticks(InputState& state, std::span<const RawEvent> events, u32 cursor, SimTick from,
               SimTick to, const ReplayOptions& options) {
  return feed_ticks(state, events, {}, ReplayCursor{cursor, 0}, from, to, OutsideVisitor{}, options)
      .event;
}

ReplayCursor feed_ticks(InputState& state, std::span<const RawEvent> events,
                        std::span<const OutsideWrite> outside, ReplayCursor cursor, SimTick from,
                        SimTick to, const OutsideVisitor& visitor, const ReplayOptions& options) {
  const u32 count = static_cast<u32>(events.size());
  const u32 outside_count = static_cast<u32>(outside.size());
  while (cursor.event < count && events[cursor.event].tick < from)
    ++cursor.event;
  while (cursor.outside < outside_count && outside[cursor.outside].tick < from)
    ++cursor.outside;
  if (to < from) return cursor;
  for (SimTick t = from;; ++t) {
    // A tick's outside writes before the tick begins: the session took them at a boundary.
    while (cursor.outside < outside_count && outside[cursor.outside].tick == t) {
      if (visitor.on_write != nullptr) visitor.on_write(visitor.user, outside[cursor.outside]);
      ++cursor.outside;
    }
    state.begin_tick(t);
    while (cursor.event < count && events[cursor.event].tick == t)
      state.feed(events[cursor.event++]);
    state.end_tick();
    if (options.on_tick != nullptr) options.on_tick(options.user, t, state);
    if (t == to) break;
  }
  return cursor;
}

bool InputLog::check_map(const InputState& state, std::string* error) const {
  const ActionMap* bound_map = state.map();
  if (bound_map == nullptr) {
    if (error != nullptr) *error = "input log: replay needs an InputState with an action map";
    return false;
  }
  const u64 actual = bound_map->hash();
  if (actual != map_hash_) {
    if (error != nullptr) {
      *error = "input log: recorded against action map " + std::to_string(map_hash_) +
               ", replayed against " + std::to_string(actual) + "; rebinding invalidates a replay";
    }
    return false;
  }
  return true;
}

bool InputLog::replay(InputState& state, SimTick from, SimTick to, const ReplayOptions& options,
                      std::string* error) const {
  if (!check_map(state, error)) return false;
  (void)feed_ticks(state, events(), 0, from, to, options);
  return true;
}

bool InputLog::replay(InputState& state, SimTick from, SimTick to, const OutsideVisitor& visitor,
                      const ReplayOptions& options, std::string* error) const {
  if (!check_map(state, error)) return false;
  (void)feed_ticks(state, events(), outside_writes(), ReplayCursor{}, from, to, visitor, options);
  return true;
}

// ---- the journal (T216)
// --------------------------------------------------------------------------

InputLogJournal::~InputLogJournal() { close(); }

io::Status InputLogJournal::open(std::string_view native_path, u64 map_hash,
                                 const JsonValue& session, bool outside_writes) {
  // A journal taken by a session's end opens nothing again: an open truncates (T216's review, H1).
  if (taken_.load(std::memory_order_acquire)) return io::Status::IoError;
  close();
  events_written_ = 0;
  outside_written_ = 0;
  outside_writes_ = outside_writes;
  appends_ = 0;
  through_ = SimTick{0};
  failed_ = false;
  const std::filesystem::path path(
      std::u8string_view(reinterpret_cast<const char8_t*>(native_path.data()), native_path.size()));
  std::FILE* f = nullptr;
#if defined(_WIN32)
  // Shared for reading, so a tool that tails the journal while the session runs can.
  f = ::_wfsopen(path.c_str(), L"wb", _SH_DENYWR);
#else
  f = std::fopen(path.c_str(), "wb");
#endif
  if (f == nullptr) return io::Status::IoError;
  file_ = f;
  // Version 2 as it always was, or version 3 and the journal key for a session that can take a
  // write from outside (T316).
  const u32 version = outside_writes ? k_outside_write_log_version : k_journal_log_version;
  std::string text =
      write_json(header_json(map_hash, session, version, outside_writes), {.pretty = false});
  text.push_back('\n');
  if (std::fwrite(text.data(), 1, text.size(), f) != text.size() || std::fflush(f) != 0) {
    close();
    return io::Status::IoError;
  }
  return io::Status::Ok;
}

io::Status InputLogJournal::append(std::span<const RawEvent> events, SimTick through) noexcept {
  return append(events, {}, through);
}

io::Status InputLogJournal::append(std::span<const RawEvent> events,
                                   std::span<const OutsideWrite> outside,
                                   SimTick through) noexcept {
  std::FILE* f = static_cast<std::FILE*>(file_);
  if (f == nullptr || failed_) return io::Status::IoError;
  // Refused before a byte is written, so the journal is whole and stays good (T316): an outside
  // write in a journal whose header is version 2, and an entry with no spelling the loader takes.
  if (!outside.empty() && !outside_writes_) return io::Status::IoError;
  for (const OutsideWrite& w : outside) {
    if (!outside_write_valid(w)) return io::Status::IoError;
  }
  bool ok = true;
  char line[128];
  u32 next_outside = 0;
  const auto write_outside = [&](const OutsideWrite& w) noexcept {
    char buffer[k_outside_line_bytes];
    LineSink sink{buffer, sizeof(buffer)};
    outside_line(sink, w);
    const usize n = sizeof(buffer) - sink.left;
    ok = ok && sink.fits && std::fwrite(buffer, 1, n, f) == n;
  };
  for (const RawEvent& e : events) {
    // A tick's outside writes before its events, as `save` writes them.
    while (ok && next_outside < outside.size() && outside[next_outside].tick <= e.tick)
      write_outside(outside[next_outside++]);
    if (!ok) break;
    // The bytes `save` writes for the same event (T216's review, L6): integers by printf, which
    // no locale changes, and the value by the canonical writer's own spelling (shortest
    // round-trip, `std::to_chars`, never the C locale's decimal separator), through `line_value`.
    const int head =
        std::snprintf(line, sizeof(line), "[%llu,\"%s\",%u,",
                      static_cast<unsigned long long>(e.tick.value), source_name(e.source), e.code);
    ok = ok && head > 0 && static_cast<usize>(head) < sizeof(line);
    if (!ok) break;
    LineSink sink{line + head, sizeof(line) - static_cast<usize>(head)};
    (void)json_format::number(sink, line_value(e.value));
    char tail[16];
    const int tail_n = std::snprintf(tail, sizeof(tail), ",%u]\n", e.device);
    if (tail_n > 0) sink.append(tail, static_cast<usize>(tail_n));
    const usize n = sizeof(line) - sink.left;
    ok = sink.fits && tail_n > 0 && std::fwrite(line, 1, n, f) == n;
  }
  while (ok && next_outside < outside.size())
    write_outside(outside[next_outside++]);
  const int n = std::snprintf(line, sizeof(line), "{\"through\":%llu}\n",
                              static_cast<unsigned long long>(through.value));
  ok = ok && n > 0 && std::fwrite(line, 1, static_cast<usize>(n), f) == static_cast<usize>(n);
  ok = std::fflush(f) == 0 && ok;
  if (!ok) {
    failed_ = true;  // a short write leaves a line cut; nothing after it would load
    return io::Status::IoError;
  }
  events_written_ += events.size();
  outside_written_ += outside.size();
  ++appends_;
  through_ = through;
  return io::Status::Ok;
}

void InputLogJournal::close() noexcept {
  if (file_ != nullptr) (void)std::fclose(static_cast<std::FILE*>(file_));
  file_ = nullptr;
}

void InputLogJournal::take() noexcept {
  taken_.store(true, std::memory_order_release);
  close();
}

}  // namespace engine::input
