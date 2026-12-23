// The input log holds a write that came from outside (roadmap T316, first stage;
// docs/subsystems/input.md, "A write from outside"): an entry of its own in the log's lines, the
// tick it was taken at, a kind the host defines and up to twelve doubles, replayed before the
// events of its tick. Nothing here knows what a camera is, and nothing here needs a device.
#include <core/containers/vector.h>
#include <core/json/json.h>
#include <core/memory/memory.h>
#include <foundation/input/input_log.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>

#if !defined(ENGINE_SOURCE_DIR)
#error "ENGINE_SOURCE_DIR must name the repository root; see foundation/input/CMakeLists.txt"
#endif

using namespace engine;
using namespace engine::input;

using TempDir = test::TempDir;

namespace {

constexpr u32 k_key_w = 26;
constexpr u32 k_key_space = 44;
// The kinds a host might define. The log holds any 32-bit number and reads none.
constexpr u32 k_kind_set = 1;
constexpr u32 k_kind_teleport = 2;

ActionMap make_map() {
  ActionMap map;
  const ActionId fire = map.add_action("fire", ActionKind::Button);
  map.bind(fire, Binding{Source::Key, k_key_space});
  const ActionId forward = map.add_action("forward", ActionKind::Button);
  map.bind(forward, Binding{Source::Key, k_key_w});
  const ActionId turn = map.add_action("turn", ActionKind::Axis);
  map.bind(turn, Binding{Source::MouseAxis, static_cast<u32>(MouseAxisCode::X), 0.01f});
  return map;
}

OutsideWrite make_write(u64 tick, u32 kind, std::initializer_list<f64> values) {
  OutsideWrite w;
  w.tick = SimTick{tick};
  w.kind = kind;
  for (const f64 v : values)
    w.values[w.count++] = v;
  return w;
}

// Doubles whose bits a careless spelling loses: one printed with six digits, with seventeen
// rounded the wrong way, or read back through a float comes back a different number.
struct HardValues {
  f64 tenth = 0.1;                                        // no finite binary fraction
  f64 third = 1.0 / 3.0;                                  // seventeen significant digits
  f64 negative_zero = -0.0;                               // the sign is the only bit set
  f64 denormal = std::numeric_limits<f64>::denorm_min();  // 5e-324, one bit
  f64 largest = std::numeric_limits<f64>::max();          // 1.7976931348623157e308
  f64 last_half = 2251799813685249.5;                     // 2^51 + 1.5: the last halves
  f64 next_after_one = std::nextafter(1.0, 2.0);          // 1 + 2^-52
  f64 widened = static_cast<f64>(0.1f);                   // a float's tenth, not a double's
  f64 far_east = 1234567.890123456789;                    // a world position, millimetres matter
  f64 whole = 3.0;                                        // written "3.0", read back a float
  f64 big_whole = 9007199254740993.0;                     // 2^53 + 1 rounds to 2^53: an integer
  f64 negative = -98765.4321e-7;                          // text a reader takes as Int or Uint
};

// A steered session over 40 ticks: keys and a mouse axis, and outside writes among them, some at
// ticks with events, some at ticks with none, two at one tick, one before the first event and one
// after the last.
struct Scripted {
  Vector<RawEvent> events;
  Vector<OutsideWrite> writes;
};

Scripted scripted_session() {
  const HardValues h;
  Scripted s;
  s.writes.push_back(make_write(0, k_kind_set, {h.far_east, h.tenth, -h.far_east, h.third}));
  s.events.push_back(RawEvent{SimTick{1}, Source::Key, k_key_space, 1.0f, 0});
  s.events.push_back(RawEvent{SimTick{2}, Source::Key, k_key_space, 0.0f, 0});
  s.writes.push_back(make_write(
      4, k_kind_teleport,
      {h.negative_zero, h.denormal, h.largest, h.last_half, h.next_after_one, h.widened, h.far_east,
       h.whole, h.big_whole, h.negative, -h.largest, -h.denormal}));  // all twelve
  s.events.push_back(RawEvent{SimTick{4}, Source::Key, k_key_w, 1.0f, 0});
  s.events.push_back(
      RawEvent{SimTick{4}, Source::MouseAxis, static_cast<u32>(MouseAxisCode::X), 12.5f, 0});
  s.events.push_back(RawEvent{SimTick{9}, Source::Key, k_key_w, 0.0f, 0});
  s.writes.push_back(make_write(17, k_kind_set, {}));  // no payload at all
  s.writes.push_back(make_write(17, 0xFFFFFFFFu, {h.third}));
  s.events.push_back(RawEvent{SimTick{20}, Source::Key, k_key_space, 1.0f, 0});
  s.writes.push_back(make_write(21, k_kind_teleport, {h.tenth, h.tenth, h.tenth}));
  s.events.push_back(RawEvent{SimTick{22}, Source::Key, k_key_space, 0.0f, 0});
  s.events.push_back(RawEvent{SimTick{30}, Source::Key, k_key_w, 1.0f, 0});
  s.writes.push_back(make_write(38, k_kind_set, {h.negative_zero}));
  return s;
}

InputLog log_of(const ActionMap& map, const Scripted& s) {
  InputLog log;
  log.set_map(map);
  for (const RawEvent& e : s.events)
    log.record(e);
  for (const OutsideWrite& w : s.writes)
    REQUIRE(log.record_outside(w));
  return log;
}

// Bit for bit: `==` on a double calls -0.0 and 0.0 equal, and this row's point is that they are
// not the same recording.
bool same_bits(const OutsideWrite& a, const OutsideWrite& b) {
  return a.tick.value == b.tick.value && a.kind == b.kind && a.count == b.count &&
         std::memcmp(a.values, b.values, sizeof(a.values)) == 0;
}

// What a replay did, in the order it did it: a tick's state digest, or an outside write handed
// over. Two replays that made the same steps are the same session.
struct Step {
  bool write = false;
  u64 tick = 0;
  u64 digest = 0;
  OutsideWrite entry{};
};
struct Steps {
  Vector<Step> steps;
};
void step_tick(void* user, SimTick tick, const InputState& state) {
  static_cast<Steps*>(user)->steps.push_back(Step{false, tick.value, state.state_hash(), {}});
}
void step_write(void* user, const OutsideWrite& write) {
  static_cast<Steps*>(user)->steps.push_back(Step{true, write.tick.value, 0, write});
}
void check_same_steps(const Steps& a, const Steps& b) {
  REQUIRE(a.steps.size() == b.steps.size());
  for (u32 i = 0; i < a.steps.size(); ++i) {
    INFO("step " << i);
    CHECK(a.steps[i].write == b.steps[i].write);
    CHECK(a.steps[i].tick == b.steps[i].tick);
    CHECK(a.steps[i].digest == b.steps[i].digest);
    CHECK(same_bits(a.steps[i].entry, b.steps[i].entry));
  }
}

Steps replay_steps(const InputLog& log, const ActionMap& map, u64 from, u64 to) {
  InputState state(map);
  Steps out;
  std::string error;
  REQUIRE_MESSAGE(log.replay(state, SimTick{from}, SimTick{to}, OutsideVisitor{&step_write, &out},
                             ReplayOptions{&step_tick, &out}, &error),
                  error);
  return out;
}

std::string read_text(const std::string& path) {
  std::string text;
  REQUIRE(io::read_file(path, text) == io::Status::Ok);
  return text;
}

Vector<std::string> lines_of(const std::string& text) {
  Vector<std::string> lines;
  for (usize begin = 0; begin < text.size();) {
    const usize end = text.find('\n', begin);
    const usize stop = end == std::string::npos ? text.size() : end;
    lines.push_back(text.substr(begin, stop - begin));
    begin = stop + 1;
  }
  return lines;
}

const char* const k_v1 = "{\"columns\":[],\"map\":1,\"type\":\"engine.input.log\",\"version\":1}\n";
const char* const k_v2 = "{\"columns\":[],\"map\":1,\"type\":\"engine.input.log\",\"version\":2}\n";
const char* const k_v3 = "{\"columns\":[],\"map\":1,\"type\":\"engine.input.log\",\"version\":3}\n";
const char* const k_v3_journal =
    "{\"columns\":[],\"journal\":true,\"map\":1,\"type\":\"engine.input.log\",\"version\":3}\n";

}  // namespace

// Fails when a saved outside write comes back with one bit of a value changed (a value written
// with fewer digits than it needs, a zero's sign dropped, a count or kind lost), when the saved
// text is not what a second save of the loaded log writes, or when the loaded log's replay makes
// a step the recorded one did not.
TEST_CASE("input log outside: events and outside writes save, load and replay bit for bit") {
  const TempDir tmp("engine_input_outside");
  const ActionMap map = make_map();
  const Scripted session = scripted_session();
  const InputLog log = log_of(map, session);
  REQUIRE(log.outside_writes().size() == session.writes.size());
  CHECK(log.size() == session.events.size());  // an outside write is not an event
  CHECK(log.first_tick().value == 0);          // the write before the first event
  CHECK(log.last_tick().value == 38);          // and the one after the last

  const std::string path = tmp.file("steered.jsonl");
  REQUIRE(log.save(path) == io::Status::Ok);
  const std::string text = read_text(path);
  const Vector<std::string> lines = lines_of(text);
  REQUIRE(lines.size() == 1 + session.events.size() + session.writes.size());

  // The header says version 3, so a build from before outside writes refuses the file by its
  // version, and it is a whole save: no journal key.
  JsonValue header;
  REQUIRE(parse_json(lines[0], header).ok);
  u64 version = 0;
  REQUIRE(header.find("version") != nullptr);
  REQUIRE(header.find("version")->get_u64(version));
  CHECK(version == 3);
  CHECK(version == k_log_version);
  CHECK(header.find("journal") == nullptr);

  // The line's exact form, and how it writes a double: the shortest decimal that reads back to
  // the same bits.
  CHECK(lines[1] ==
        "{\"outside\":[0,1,[1234567.8901234567,0.1,-1234567.8901234567,"
        "0.3333333333333333]]}");
  CHECK(lines[4] ==
        "{\"outside\":[4,2,[-0.0,5e-324,1.7976931348623157e+308,2251799813685249.5,"
        "1.0000000000000002,0.10000000149011612,1234567.8901234567,3.0,"
        "9007199254740992.0,-0.00987654321,-1.7976931348623157e+308,-5e-324]]}");
  CHECK(lines[8] == "{\"outside\":[17,1,[]]}");
  CHECK(lines[9] == "{\"outside\":[17,4294967295,[0.3333333333333333]]}");

  InputLog loaded;
  std::string error;
  REQUIRE_MESSAGE(loaded.load(path, &error) == io::Status::Ok, error);
  CHECK(loaded.map_hash() == log.map_hash());
  CHECK_FALSE(loaded.has_through());
  CHECK_FALSE(loaded.dropped_tail().dropped);
  REQUIRE(loaded.size() == log.size());
  REQUIRE(loaded.outside_writes().size() == session.writes.size());
  for (u32 i = 0; i < session.writes.size(); ++i) {
    INFO("outside write " << i);
    CHECK(same_bits(loaded.outside_writes()[i], session.writes[i]));
  }
  // The sign of a zero is one of the bits.
  CHECK(std::signbit(loaded.outside_writes()[1].values[0]));
  CHECK(std::signbit(loaded.outside_writes()[5].values[0]));

  // Canonical: what was loaded saves to the same bytes.
  const std::string again = tmp.file("again.jsonl");
  REQUIRE(loaded.save(again) == io::Status::Ok);
  CHECK(read_text(again) == text);

  // And replays to the same steps, entry for entry, over the log's whole range and one tick more
  // on each side of nothing.
  const Steps recorded = replay_steps(log, map, 0, 40);
  const Steps replayed = replay_steps(loaded, map, 0, 40);
  check_same_steps(recorded, replayed);
  u32 handed = 0;
  for (const Step& s : replayed.steps)
    handed += s.write ? 1u : 0u;
  CHECK(handed == session.writes.size());
  CHECK(replayed.steps.size() == 41 + session.writes.size());

  // The states are the events' alone: a replay that passes the outside writes over (no visitor,
  // and the form with no outside span at all) ends every tick in the same digest.
  InputState plain(map);
  Steps plain_steps;
  REQUIRE(loaded.replay(plain, SimTick{0}, SimTick{40}, ReplayOptions{&step_tick, &plain_steps},
                        &error));
  REQUIRE(plain_steps.steps.size() == 41);
  u32 at = 0;
  for (const Step& s : replayed.steps) {
    if (s.write) continue;
    CHECK(s.digest == plain_steps.steps[at].digest);
    ++at;
  }
}

// Fails when a save of a log that holds no outside write differs by one byte from the file the
// repository holds, which `main` wrote: a header that says version 3, a journal key, a changed
// spelling of an event. This is what lets `k_saved_log_version` stay 1.
TEST_CASE("input log outside: a log with none saves to the bytes it always did") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/content/input-logs", "content/input-logs");
  const char* const files[] = {"f710.jsonl", "t16000m.jsonl", "t300.jsonl",
                               "sessions/fly-synthetic.jsonl", "sessions/fly-synthetic-v1.jsonl"};
  const TempDir tmp("engine_input_outside_none");
  u32 number = 0;
  for (const char* file : files) {
    INFO("recording: " << file);
    const std::string committed = read_text(io::join_path(dir, file));
    REQUIRE(committed.size() > 100);
    InputLog log;
    std::string error;
    REQUIRE_MESSAGE(log.load(io::join_path(dir, file), &error) == io::Status::Ok, error);
    REQUIRE(log.size() > 0);
    CHECK(log.outside_writes().empty());
    const std::string out = tmp.file(("saved-" + std::to_string(number++) + ".jsonl").c_str());
    REQUIRE(log.save(out) == io::Status::Ok);
    const std::string saved = read_text(out);
    // Whole, the header with it: the loaded log keeps the map hash and the session block the
    // file had.
    CHECK(saved.size() == committed.size());
    CHECK(saved == committed);
    CHECK(saved.find("\"version\":1}") != std::string::npos);

    // An outside write recorded and then cleared leaves no trace either.
    REQUIRE(log.record_outside(make_write(log.last_tick().value, k_kind_set, {1.0})));
    Vector<RawEvent> events;
    for (const RawEvent& e : log.events())
      events.push_back(e);
    log.clear();
    CHECK(log.outside_writes().empty());
    for (const RawEvent& e : events)
      log.record(e);
    REQUIRE(log.save(out) == io::Status::Ok);
    CHECK(read_text(out) == committed);
  }
}

// Fails when two writes at one tick swap, when a write at a tick with events is handed over
// after that tick began, when a replay fed a few ticks at a time hands over a different sequence
// from one call, or when a write stamped before the range is handed over anyway.
TEST_CASE("input log outside: a tick's outside writes come first, in the order recorded") {
  const TempDir tmp("engine_input_outside_order");
  const ActionMap map = make_map();
  InputLog log;
  log.set_map(map);
  // The events of tick 5 are recorded before the writes, as a session that stamps its pending
  // events ahead would: the two runs are merged by tick, a tick's writes first.
  log.record(RawEvent{SimTick{3}, Source::Key, k_key_w, 1.0f, 0});
  log.record(RawEvent{SimTick{5}, Source::Key, k_key_space, 1.0f, 0});
  log.record(RawEvent{SimTick{5}, Source::Key, k_key_w, 0.0f, 0});
  REQUIRE(log.record_outside(make_write(5, k_kind_teleport, {1.0, 2.0, 3.0})));
  REQUIRE(log.record_outside(make_write(5, k_kind_set, {4.0})));
  REQUIRE(log.record_outside(make_write(7, k_kind_set, {5.0})));

  const std::string path = tmp.file("order.jsonl");
  REQUIRE(log.save(path) == io::Status::Ok);
  const Vector<std::string> lines = lines_of(read_text(path));
  REQUIRE(lines.size() == 7);
  CHECK(lines[1] == "[3,\"key\",26,1.0,0]");
  CHECK(lines[2] == "{\"outside\":[5,2,[1.0,2.0,3.0]]}");
  CHECK(lines[3] == "{\"outside\":[5,1,[4.0]]}");
  CHECK(lines[4] == "[5,\"key\",44,1.0,0]");
  CHECK(lines[5] == "[5,\"key\",26,0.0,0]");
  CHECK(lines[6] == "{\"outside\":[7,1,[5.0]]}");

  InputLog loaded;
  std::string error;
  REQUIRE_MESSAGE(loaded.load(path, &error) == io::Status::Ok, error);
  const Steps whole = replay_steps(loaded, map, 0, 8);
  // ticks 0..4, then the two writes of 5 in the order recorded, tick 5, tick 6, the write, 7, 8.
  REQUIRE(whole.steps.size() == 9 + 3);
  CHECK_FALSE(whole.steps[4].write);
  CHECK(whole.steps[4].tick == 4);
  REQUIRE(whole.steps[5].write);
  CHECK(whole.steps[5].entry.kind == k_kind_teleport);
  CHECK(whole.steps[5].entry.count == 3);
  REQUIRE(whole.steps[6].write);
  CHECK(whole.steps[6].entry.kind == k_kind_set);
  CHECK(whole.steps[6].entry.values[0] == 4.0);
  CHECK_FALSE(whole.steps[7].write);
  CHECK(whole.steps[7].tick == 5);
  CHECK_FALSE(whole.steps[8].write);
  REQUIRE(whole.steps[9].write);
  CHECK(whole.steps[9].tick == 7);
  CHECK_FALSE(whole.steps[10].write);
  CHECK(whole.steps[10].tick == 7);
  check_same_steps(whole, replay_steps(log, map, 0, 8));

  // A frame's worth at a time, each call taking up the cursors the last returned.
  for (const u64 stride : {u64{1}, u64{2}, u64{3}, u64{5}}) {
    INFO("ticks a call: " << stride);
    InputState state(map);
    Steps pieces;
    ReplayCursor cursor;
    for (u64 from = 0; from <= 8; from += stride) {
      const u64 to = from + stride - 1 < 8 ? from + stride - 1 : 8;
      cursor = feed_ticks(state, loaded.events(), loaded.outside_writes(), cursor, SimTick{from},
                          SimTick{to}, OutsideVisitor{&step_write, &pieces},
                          ReplayOptions{&step_tick, &pieces});
    }
    CHECK(cursor.event == loaded.size());
    CHECK(cursor.outside == loaded.outside_writes().size());
    check_same_steps(whole, pieces);
  }

  // A range that starts past a write skips it, as it skips an event stamped before the range.
  const Steps late = replay_steps(loaded, map, 6, 8);
  REQUIRE(late.steps.size() == 3 + 1);
  CHECK_FALSE(late.steps[0].write);
  REQUIRE(late.steps[1].write);
  CHECK(late.steps[1].tick == 7);
  // An empty range feeds nothing and hands nothing over.
  InputState state(map);
  Steps none;
  const ReplayCursor cursor =
      feed_ticks(state, loaded.events(), loaded.outside_writes(), ReplayCursor{}, SimTick{6},
                 SimTick{5}, OutsideVisitor{&step_write, &none}, ReplayOptions{&step_tick, &none});
  CHECK(none.steps.empty());
  CHECK(cursor.outside == 2);  // past the two stamped before tick 6

  // A file whose write follows an event of its own tick (a journal's append cannot go back) is
  // in tick order and loads; the write is still handed over before that tick, and a save writes
  // it there.
  const std::string after = tmp.file("after.jsonl");
  REQUIRE(io::write_file(after, std::string(k_v3) + "[5,\"key\",44,1.0,0]\n"
                                                    "{\"outside\":[5,1,[4.0]]}\n") ==
          io::Status::Ok);
  InputLog late_write;
  REQUIRE_MESSAGE(late_write.load(after, &error) == io::Status::Ok, error);
  late_write.set_map(map);
  const Steps reordered = replay_steps(late_write, map, 5, 5);
  REQUIRE(reordered.steps.size() == 2);
  CHECK(reordered.steps[0].write);
  CHECK_FALSE(reordered.steps[1].write);
  REQUIRE(late_write.save(after) == io::Status::Ok);
  const Vector<std::string> canonical = lines_of(read_text(after));
  REQUIRE(canonical.size() == 3);
  CHECK(canonical[1] == "{\"outside\":[5,1,[4.0]]}");
}

// Hostile logs: the text of a file a client can hand a replay, built by a function so a fuzz
// target for the log can lift it as seeds when it exists (docs/experiments/fuzzing-design.md,
// stage 3; there is none today).
namespace hostile_outside_write {

struct Case {
  const char* name;
  std::string text;
  const char* says;  // what the refusal names
};

Vector<Case> cases() {
  const std::string v3 = k_v3;
  Vector<Case> out;
  // A missing field: no payload, no kind, nothing at all, and a body that is not an array.
  out.push_back({"no_values", v3 + "{\"outside\":[4,1]}\n", "a field is missing"});
  out.push_back({"no_kind", v3 + "{\"outside\":[4,[1.0]]}\n", "a field is missing"});
  out.push_back({"empty", v3 + "{\"outside\":[]}\n", "a field is missing"});
  out.push_back({"not_array", v3 + "{\"outside\":{\"tick\":4}}\n", "a field is missing"});
  out.push_back({"values_not_array", v3 + "{\"outside\":[4,1,2.0]}\n", "a field is missing"});
  out.push_back({"extra_field", v3 + "{\"outside\":[4,1,[1.0],7]}\n", "a field is missing"});
  // A field of the wrong type.
  out.push_back({"tick_string", v3 + "{\"outside\":[\"4\",1,[1.0]]}\n", "not a whole number"});
  out.push_back({"tick_negative", v3 + "{\"outside\":[-4,1,[1.0]]}\n", "not a whole number"});
  out.push_back({"tick_fraction", v3 + "{\"outside\":[4.5,1,[1.0]]}\n", "not a whole number"});
  out.push_back({"kind_negative", v3 + "{\"outside\":[4,-1,[1.0]]}\n", "not a whole number"});
  out.push_back(
      {"kind_wide", v3 + "{\"outside\":[4,4294967296,[1.0]]}\n", "does not fit in 32 bits"});
  // A value that is no finite number: JSON has no spelling for a NaN or an infinity, so they
  // arrive as null, as a word the parser refuses, or as a number past a double's range.
  out.push_back({"value_null", v3 + "{\"outside\":[4,1,[1.0,null]]}\n", "not a finite number"});
  out.push_back({"value_string", v3 + "{\"outside\":[4,1,[\"1.0\"]]}\n", "not a finite number"});
  out.push_back({"value_nested", v3 + "{\"outside\":[4,1,[[1.0]]]}\n", "not a finite number"});
  out.push_back({"value_nan", v3 + "{\"outside\":[4,1,[NaN]]}\n[9,\"key\",4,1.0,0]\n", ""});
  out.push_back(
      {"value_infinity", v3 + "{\"outside\":[4,1,[-Infinity]]}\n[9,\"key\",4,1.0,0]\n", ""});
  out.push_back(
      {"value_huge", v3 + "{\"outside\":[4,1,[1e999]]}\n[9,\"key\",4,1.0,0]\n", "invalid number"});
  // A payload too long: thirteen values.
  out.push_back({"too_long",
                 v3 + "{\"outside\":[4,1,[1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0,"
                      "13.0]]}\n",
                 "at most 12 fit one entry"});
  // A tick that runs backwards: behind an event, behind another write, and an event behind a
  // write.
  out.push_back({"behind_event", v3 + "[9,\"key\",4,1.0,0]\n{\"outside\":[4,1,[1.0]]}\n",
                 "an outside write goes back in time"});
  out.push_back({"behind_write", v3 + "{\"outside\":[9,1,[1.0]]}\n{\"outside\":[4,1,[1.0]]}\n",
                 "an outside write goes back in time"});
  out.push_back({"event_behind_write", v3 + "{\"outside\":[9,1,[1.0]]}\n[4,\"key\",4,1.0,0]\n",
                 "not in tick order"});
  // A span a replay would walk for ever: a write 2^62 ticks after the first line, and an event
  // that far after a write.
  out.push_back({"write_far",
                 v3 + "[0,\"key\",4,1.0,0]\n{\"outside\":[4611686018427387904,1,[]]}\n",
                 "at most 145152000 (seven days at 240 Hz)"});
  out.push_back({"event_far",
                 v3 + "{\"outside\":[0,1,[]]}\n[4611686018427387904,\"key\",4,1.0,0]\n",
                 "at most 145152000 (seven days at 240 Hz)"});
  // An outside write where the version says there is none: a version-1 save and a version-2
  // journal are what they always were, and a line of a later version in one is a broken file.
  out.push_back({"in_v1", std::string(k_v1) + "{\"outside\":[4,1,[1.0]]}\n",
                 "an outside write in a version-1 log"});
  out.push_back({"in_v2", std::string(k_v2) + "{\"outside\":[4,1,[1.0]]}\n{\"through\":5}\n",
                 "an outside write in a version-2 log"});
  // Version 3 is a journal only when its header says so.
  out.push_back({"through_in_save", v3 + "[1,\"key\",4,1.0,0]\n{\"through\":4}\n",
                 "does not say it is a journal"});
  out.push_back({"journal_not_bool",
                 "{\"journal\":1,\"map\":1,\"type\":\"engine.input.log\",\"version\":3}\n",
                 "journal is not true or false"});
  // A journal: a through line behind an outside write, and a write behind a through line.
  out.push_back({"through_behind_write",
                 std::string(k_v3_journal) + "{\"outside\":[9,1,[1.0]]}\n{\"through\":4}\n",
                 "a through line goes back in time"});
  out.push_back({"write_behind_through",
                 std::string(k_v3_journal) + "{\"through\":9}\n{\"outside\":[4,1,[1.0]]}\n"
                                             "{\"through\":10}\n",
                 "an outside write goes back in time"});
  // Another key beside it, or another key in its place.
  out.push_back({"two_keys", v3 + "{\"outside\":[4,1,[1.0]],\"through\":4}\n", ""});
  out.push_back({"other_key", v3 + "{\"inside\":[4,1,[1.0]]}\n", ""});
  return out;
}

}  // namespace hostile_outside_write

// Fails when a malformed outside-write line loads (in whole or in part: the log must be left
// empty), when its refusal does not say what was wrong, or when one reaches an `ENGINE_ASSERT`
// (this binary is built with asserts in the debug presets, and an assert ends the run).
TEST_CASE("input log outside hostile: a malformed outside write is refused by name") {
  const TempDir tmp("engine_input_outside_hostile");
  for (const hostile_outside_write::Case& c : hostile_outside_write::cases()) {
    INFO("case: " << c.name);
    const std::string path = tmp.file((std::string(c.name) + ".jsonl").c_str());
    REQUIRE(io::write_file(path, c.text) == io::Status::Ok);
    InputLog log;
    std::string error;
    CHECK(log.load(path, &error) == io::Status::IoError);
    CHECK_FALSE(error.empty());
    CHECK(error.rfind("input log: ", 0) == 0);
    CHECK_MESSAGE(error.find(c.says) != std::string::npos, error);
    CHECK(log.empty());
    CHECK(log.outside_writes().empty());
    CHECK(log.map_hash() == 0);
  }

  // The bounds themselves load: twelve values, the widest kind, the largest double, a span at
  // the bound, and a version-3 log with no outside write in it at all.
  const auto loads = [&](const char* name, const std::string& text) {
    const std::string path = tmp.file(name);
    REQUIRE(io::write_file(path, text) == io::Status::Ok);
    InputLog log;
    std::string error;
    CHECK_MESSAGE(log.load(path, &error) == io::Status::Ok, name << ": " << error);
    return log.outside_writes().size();
  };
  CHECK(loads("twelve.jsonl", std::string(k_v3) +
                                  "{\"outside\":[4,4294967295,[1,2,3,4,5,6,7,8,9,10,11,"
                                  "1.7976931348623157e308]]}\n") == 1);
  CHECK(loads("span_at.jsonl", std::string(k_v3) + "[7,\"key\",4,1.0,0]\n{\"outside\":[" +
                                   std::to_string(7 + k_max_log_tick_span) + ",1,[]]}\n") == 1);
  CHECK(loads("v3_plain.jsonl", std::string(k_v3) + "[7,\"key\",4,1.0,0]\n") == 0);
  CHECK(loads("crlf.jsonl", std::string(k_v3) + "{\"outside\":[4,1,[1.0]]}\r\n\r\n") == 1);

  // What a host hands `record_outside` came through a socket too: refused, nothing appended, and
  // no assert.
  InputLog log;
  OutsideWrite bad = make_write(4, k_kind_set, {1.0, std::numeric_limits<f64>::quiet_NaN()});
  CHECK_FALSE(outside_write_valid(bad));
  CHECK_FALSE(log.record_outside(bad));
  bad.values[1] = std::numeric_limits<f64>::infinity();
  CHECK_FALSE(log.record_outside(bad));
  bad.values[1] = -std::numeric_limits<f64>::infinity();
  CHECK_FALSE(log.record_outside(bad));
  bad.values[1] = 2.0;
  bad.count = k_outside_write_values + 1;
  CHECK_FALSE(outside_write_valid(bad));
  CHECK_FALSE(log.record_outside(bad));
  CHECK(log.outside_writes().empty());
  // A value past `count` is not the entry's: it may be anything, and is stored as zero.
  OutsideWrite loose = make_write(4, k_kind_set, {1.0});
  loose.values[5] = std::numeric_limits<f64>::quiet_NaN();
  REQUIRE(log.record_outside(loose));
  CHECK(log.outside_writes()[0].values[5] == 0.0);
  CHECK(log.outside_writes()[0] == make_write(4, k_kind_set, {1.0}));
}

// Fails when a journal's outside write is spelled differently from a save's, when an append
// allocates, when a cut anywhere in the tail loads an entry the session had not vouched for with
// a through line (or refuses the file), or when a journal opened for a session that takes no
// outside write is not the version-2 bytes it always was.
TEST_CASE("input log outside journal: a torn tail drops back to the last whole through line") {
  const TempDir tmp("engine_input_outside_journal");
  const ActionMap map = make_map();
  const Scripted session = scripted_session();
  const std::string path = tmp.file("journal.jsonl");
  JsonValue block = JsonValue::object();
  block.set("type", "test.session");

  // An append every ten ticks of what the session recorded since: ticks 0..9, 10..19, 20..29,
  // 30..39, each with the outside writes and the events of its ticks.
  struct Whole {
    usize bytes;
    u64 through;
    u32 events;
    u32 writes;
  };
  Vector<Whole> appends;
  InputLogJournal journal;
  REQUIRE(journal.open(path, map.hash(), block, true) == io::Status::Ok);
  u32 event_from = 0;
  u32 write_from = 0;
  for (u64 through = 9; through <= 39; through += 10) {
    u32 event_to = event_from;
    while (event_to < session.events.size() && session.events[event_to].tick.value <= through)
      ++event_to;
    u32 write_to = write_from;
    while (write_to < session.writes.size() && session.writes[write_to].tick.value <= through)
      ++write_to;
    const mem::Stats before = mem::total_stats();
    REQUIRE(journal.append(std::span<const RawEvent>(session.events.data() + event_from,
                                                     event_to - event_from),
                           std::span<const OutsideWrite>(session.writes.data() + write_from,
                                                         write_to - write_from),
                           SimTick{through}) == io::Status::Ok);
    CHECK(mem::total_stats().allocation_count == before.allocation_count);
    event_from = event_to;
    write_from = write_to;
    std::ifstream in(path, std::ios::binary);
    const std::string on_disk((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    appends.push_back(Whole{on_disk.size(), through, event_to, write_to});
  }
  CHECK(journal.appends() == 4);
  CHECK(journal.events_written() == session.events.size());
  CHECK(journal.outside_written() == session.writes.size());
  journal.close();
  const std::string whole = read_text(path);
  REQUIRE(whole.size() == appends.back().bytes);

  // The header is version 3 and says it is a journal; every other line that is not a through
  // line is, byte for byte and in order, a line of the same session saved whole.
  const Vector<std::string> journal_lines = lines_of(whole);
  CHECK(journal_lines[0].find("\"version\":3") != std::string::npos);
  CHECK(journal_lines[0].find("\"journal\":true") != std::string::npos);
  const std::string saved_path = tmp.file("saved.jsonl");
  REQUIRE(log_of(map, session).save(saved_path) == io::Status::Ok);
  const Vector<std::string> saved_lines = lines_of(read_text(saved_path));
  u32 at = 1;
  for (u32 i = 1; i < journal_lines.size(); ++i) {
    if (journal_lines[i].rfind("{\"through\":", 0) == 0) continue;
    REQUIRE(at < saved_lines.size());
    CHECK(journal_lines[i] == saved_lines[at]);
    ++at;
  }
  CHECK(at == saved_lines.size());

  // Whole, it loads to everything, with the last through tick.
  const std::string cut_path = tmp.file("cut.jsonl");
  {
    InputLog log;
    std::string error;
    REQUIRE_MESSAGE(log.load(path, &error) == io::Status::Ok, error);
    CHECK(log.size() == session.events.size());
    REQUIRE(log.outside_writes().size() == session.writes.size());
    for (u32 i = 0; i < session.writes.size(); ++i)
      CHECK(same_bits(log.outside_writes()[i], session.writes[i]));
    CHECK(log.through().value == 39);
    CHECK_FALSE(log.dropped_tail().dropped);
  }

  // Cut at every byte from the end of the first append to the end of the file: mid-key, mid-tick,
  // in the middle of a double, between an outside write and its through line. Each loads to the
  // last whole through line before the cut and holds exactly the entries that append vouched for.
  u32 torn_cuts = 0;
  for (usize cut = appends[0].bytes; cut <= whole.size(); ++cut) {
    INFO("cut at byte " << cut);
    u32 kept = 0;
    while (kept + 1 < appends.size() && appends[kept + 1].bytes <= cut)
      ++kept;
    REQUIRE(io::write_file(cut_path, whole.substr(0, cut)) == io::Status::Ok);
    InputLog log;
    std::string error;
    REQUIRE_MESSAGE(log.load(cut_path, &error) == io::Status::Ok, error);
    CHECK(log.size() == appends[kept].events);
    REQUIRE(log.outside_writes().size() == appends[kept].writes);
    for (u32 i = 0; i < appends[kept].writes; ++i)
      CHECK(same_bits(log.outside_writes()[i], session.writes[i]));
    REQUIRE(log.has_through());
    CHECK(log.through().value == appends[kept].through);
    const bool torn = cut != appends[kept].bytes;
    CHECK(log.dropped_tail().dropped == torn);
    if (torn) {
      ++torn_cuts;
      CHECK(log.dropped_tail().bytes == cut - appends[kept].bytes);
      CHECK(log.dropped_tail().through.value == appends[kept].through);
    }
  }
  // Every cut but the three that fall on a later append's end.
  CHECK(torn_cuts == whole.size() - appends[0].bytes - 3);
  CHECK(torn_cuts > 200);

  // The brief's own case, written out: a write, a through line, a torn half line.
  const std::string small = std::string(k_v3_journal) +
                            "{\"outside\":[2,2,[0.1,-0.0]]}\n"
                            "[3,\"key\",26,1.0,0]\n"
                            "{\"through\":5}\n";
  for (const char* tail :
       {"{\"outside\":[6,1,[0.33333", "{\"outside\":[6,1,[1.0]]}\n",
        "{\"outside\":[6,1,[1.0]]}\n[7,\"key\",26,0.0,0]\n{\"thro", "{\"outside\":[6,1,[1.0,"}) {
    INFO("tail: " << tail);
    REQUIRE(io::write_file(cut_path, small + tail) == io::Status::Ok);
    InputLog log;
    std::string error;
    REQUIRE_MESSAGE(log.load(cut_path, &error) == io::Status::Ok, error);
    CHECK(log.size() == 1);
    REQUIRE(log.outside_writes().size() == 1);
    CHECK(same_bits(log.outside_writes()[0], make_write(2, 2, {0.1, -0.0})));
    CHECK(log.through().value == 5);
    CHECK(log.dropped_tail().dropped);
    CHECK(log.dropped_tail().bytes == std::strlen(tail));
    CHECK(log.last_tick().value == 3);
  }
  {
    // A whole outside write after the last through line is counted as dropped, by name.
    REQUIRE(io::write_file(cut_path, small + "{\"outside\":[6,1,[1.0]]}\n{\"outside\":[6,2,[]]}\n"
                                             "[7,\"key\",26,0.0,0]\n") == io::Status::Ok);
    InputLog log;
    REQUIRE(log.load(cut_path) == io::Status::Ok);
    CHECK(log.dropped_tail().outside == 2);
    CHECK(log.dropped_tail().events == 1);
    CHECK(log.outside_writes().size() == 1);
  }

  // A journal opened for a session that takes no outside write is version 2 with no journal key,
  // the bytes it always was; an append that carries one is refused before a byte is written, and
  // the journal goes on.
  const std::string plain_path = tmp.file("plain.jsonl");
  InputLogJournal plain;
  REQUIRE(plain.open(plain_path, map.hash(), JsonValue()) == io::Status::Ok);
  const OutsideWrite one = make_write(1, k_kind_set, {1.0});
  CHECK(plain.append(std::span<const RawEvent>(session.events.data(), 2),
                     std::span<const OutsideWrite>(&one, 1), SimTick{2}) == io::Status::IoError);
  CHECK(plain.appends() == 0);
  REQUIRE(plain.append(std::span<const RawEvent>(session.events.data(), 2), SimTick{2}) ==
          io::Status::Ok);
  plain.close();
  CHECK(read_text(plain_path) ==
        "{\"columns\":[\"tick\",\"source\",\"code\",\"value\",\"device\"],\"map\":" +
            std::to_string(map.hash()) +
            ",\"type\":\"engine.input.log\",\"version\":2}\n"
            "[1,\"key\",44,1.0,0]\n[2,\"key\",44,0.0,0]\n{\"through\":2}\n");

  // An entry with no spelling the loader takes is refused the same way, in a journal that holds
  // outside writes, and the file is still whole.
  InputLogJournal strict;
  REQUIRE(strict.open(plain_path, map.hash(), JsonValue(), true) == io::Status::Ok);
  const OutsideWrite nan = make_write(1, k_kind_set, {std::numeric_limits<f64>::quiet_NaN()});
  const OutsideWrite pair[2] = {one, nan};
  CHECK(strict.append({}, std::span<const OutsideWrite>(pair, 2), SimTick{2}) ==
        io::Status::IoError);
  REQUIRE(strict.append({}, std::span<const OutsideWrite>(pair, 1), SimTick{2}) == io::Status::Ok);
  strict.close();
  InputLog reloaded;
  std::string error;
  REQUIRE_MESSAGE(reloaded.load(plain_path, &error) == io::Status::Ok, error);
  CHECK(reloaded.outside_writes().size() == 1);
  CHECK_FALSE(reloaded.dropped_tail().dropped);
}
