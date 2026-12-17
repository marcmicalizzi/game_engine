#include <core/containers/hash_map.h>
#include <foundation/profiler/frame_report.h>

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string_view>

namespace engine::profiler {

namespace {

constexpr f64 k_ms_per_ns = 1e-6;

// A moment of the capture: a time, and the event's place in the recording. **The clock is coarser
// than the code it times** (profiler.md, "Events on one tick of the clock"): on Windows it steps
// 100 ns, and a zone, a frame's end and the next frame's mark can all carry one stamp. Where the
// clock cannot tell two events apart, the order they were recorded in does, and every comparison
// that places a zone in a frame, or an end at its mark, is on this pair, never on the time alone.
struct Moment {
  i64 ns = 0;
  u64 seq = 0;
};
bool before(const Moment& a, const Moment& b) noexcept {
  return a.ns != b.ns ? a.ns < b.ns : a.seq < b.seq;
}
// What a frame ended by the capture's stop has for its end's place: after every event.
constexpr u64 k_seq_stop = ~0ull;

// One frame of the capture: its mark's index and its interval, nanoseconds from the origin, with
// the places of its mark and of what ended it (its end event, the next mark, or the stop).
struct Frame {
  u64 index = 0;
  i64 begin_ns = 0;
  i64 end_ns = 0;
  u64 begin_seq = 0;
  u64 end_seq = k_seq_stop;
  Moment begin() const noexcept { return {begin_ns, begin_seq}; }
  Moment end() const noexcept { return {end_ns, end_seq}; }
};

// One name while the report is built: its per-frame sums in `sums` (one per window frame).
struct Accumulator {
  const char* name = "";
  Vector<f64> sums;
  Vector<u8> seen;
  u64 count = 0;
  u64 outside_count = 0;
  f64 outside_ms = 0.0;
};

// One list's names and the pointers they were met by. A report reads every event once and a name
// is almost always one string literal, so a pointer met before is a hash lookup, and only a pointer
// never met is compared by its characters against the names so far: the walk of every name with
// `strcmp` for every event it replaces was events × names (batch 68's review of the capture).
struct Accumulators {
  Vector<Accumulator> list;
  HashMap<u64, u32> by_pointer;
};

Accumulator& find_or_add(Accumulators& names, const char* name, u32 frames) {
  const u64 key = static_cast<u64>(reinterpret_cast<std::uintptr_t>(name));
  if (const u32* at = names.by_pointer.find_value(key); at != nullptr) return names.list[*at];
  u32 at = 0;
  while (at < names.list.size() && std::strcmp(names.list[at].name, name) != 0)
    ++at;
  if (at == names.list.size()) {
    Accumulator& a = names.list.emplace_back();
    a.name = name;
    a.sums.resize(frames, 0.0);
    a.seen.resize(frames, 0);
  }
  names.by_pointer[key] = at;
  return names.list[at];
}

// The window frame holding `at`, or `~0u`: frames are sorted by begin and do not overlap. A frame
// holds what is at or after its mark and before what ended it, by time and then by recording: a
// zone stamped on the tick of its frame's end and recorded before that end is the frame's, and one
// recorded after it is not.
u32 frame_at(const Vector<Frame>& frames, const Moment& at) noexcept {
  u32 lo = 0, hi = frames.size();
  while (lo < hi) {
    const u32 mid = lo + (hi - lo) / 2;
    if (!before(at, frames[mid].begin()))
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == 0) return ~0u;
  return before(at, frames[lo - 1].end()) ? lo - 1 : ~0u;
}

// The frames by their marks' indices, for a value's lookup: a capture holds thousands of frames
// and a value names one, so the lookup is a binary search, not a walk. A repeated index (a host
// that numbers frames by something other than submission) names its latest mark.
class FrameIndex {
 public:
  explicit FrameIndex(const Vector<Frame>& frames) {
    for (u32 i = 0; i < frames.size(); ++i)
      entries_.push_back({frames[i].index, i});
    std::stable_sort(entries_.begin(), entries_.end(),
                     [](const Entry& a, const Entry& b) { return a.index < b.index; });
  }
  // The frame with mark `index`, or `~0u`.
  u32 find(u64 index) const noexcept {
    const Entry* end = entries_.data() + entries_.size();
    const Entry* at = std::upper_bound(entries_.data(), end, index,
                                       [](u64 v, const Entry& e) { return v < e.index; });
    if (at == entries_.data() || (at - 1)->index != index) return ~0u;
    return (at - 1)->at;
  }

 private:
  struct Entry {
    u64 index = 0;
    u32 at = 0;
  };
  Vector<Entry> entries_;
};

// `list` summarized over the frames `measured` marks (all of them when null), sorted by total,
// largest first, and cut to `max`.
void summarize(Vector<Accumulator>& list, const Vector<u8>* measured, u32 frames, u32 max,
               Vector<SeriesStats>& out, u32& dropped) {
  Vector<f64> values;
  for (Accumulator& a : list) {
    values.clear();
    SeriesStats s;
    s.name = a.name;
    for (u32 f = 0; f < frames; ++f) {
      if (measured != nullptr && (*measured)[f] == 0) continue;
      values.push_back(a.sums[f]);
      s.total_ms += a.sums[f];
      if (a.seen[f] != 0) ++s.frames_seen;
    }
    s.frames = values.size();
    s.count = a.count;
    s.outside_count = a.outside_count;
    s.outside_ms = a.outside_ms;
    const Percentiles p = percentiles(std::span<f64>(values.data(), values.size()));
    s.median_ms = p.median;
    s.p95_ms = p.p95;
    s.p99_ms = p.p99;
    s.max_ms = p.max;
    s.mean_ms = p.mean;
    out.push_back(s);
  }
  std::stable_sort(out.begin(), out.end(), [](const SeriesStats& x, const SeriesStats& y) {
    if (x.total_ms != y.total_ms) return x.total_ms > y.total_ms;
    if (x.outside_ms != y.outside_ms) return x.outside_ms > y.outside_ms;
    return std::strcmp(x.name, y.name) < 0;
  });
  if (out.size() > max) {
    dropped += out.size() - max;
    out.resize(max);
  }
}

// Whether a measured value reads as a time: NaN, an infinity or a magnitude past `k_max_value_ms`
// is a broken timer's answer, and would be undefined behaviour in the trace's cast to i64.
bool usable_ms(f64 ms) noexcept { return std::isfinite(ms) && std::fabs(ms) <= k_max_value_ms; }

// Where a capture whose buffer filled stops being whole (profiler.md, "A capture that filled").
struct Cut {
  bool truncated = false;   // events were refused
  i64 at_ns = 0;            // when the buffer filled (or, with no stamp, the last event recorded)
  bool in_frame = false;    // a frame was in progress then and is left out
  u64 frame = 0;            // its mark's index
  i64 frame_begin_ns = 0;   // and its mark: zones from here on belong to no whole frame
  u64 frame_begin_seq = 0;  // the mark's place in the recording
};

Cut cut_of(std::span<const CaptureEvent> events, const CaptureInfo& info) {
  Cut cut;
  cut.truncated = info.dropped != 0;
  if (!cut.truncated) return cut;
  if (info.full_ns >= 0) {
    cut.at_ns = info.full_ns;
  } else {
    for (const CaptureEvent& e : events)
      cut.at_ns = std::max(cut.at_ns, std::max(e.begin_ns, e.end_ns));
  }
  return cut;
}

// The capture's frames, sorted by their marks, each ended by its end event, the next mark or the
// capture's stop. **In a capture that filled**, the last frame with no end event has no known end
// — its end, and every mark after it, were refused — so it is left out and named in `cut`, rather
// than stretched to the stop (which made a 20 s capture that filled at 4 s report a 16 s frame).
Vector<Frame> frames_of(std::span<const CaptureEvent> events, const CaptureInfo& info, Cut& cut) {
  Vector<Frame> frames;
  for (u64 i = 0; i < events.size(); ++i) {
    const CaptureEvent& e = events[i];
    if (e.kind == profiling::CaptureKind::frame)
      frames.push_back({e.frame, e.begin_ns, -1, i, k_seq_stop});
  }
  // By time; marks on one tick keep the order they were recorded in (the sort is stable).
  std::stable_sort(frames.begin(), frames.end(),
                   [](const Frame& a, const Frame& b) { return a.begin_ns < b.begin_ns; });
  // Each end is matched to the latest mark of its index at or before it, found by a binary search
  // over the marks sorted by (index, moment) — the walk back from the newest frame it replaces was
  // frames² / 2 compares with a renderer's increasing indices, run twice for a report with a trace
  // (batch 68's review of the capture). "Before" is by time and then by recording, so an end
  // stamped on the tick of the next mark of its own index (a host that numbers its frames by
  // something else, ending one and marking the next in one tick) ends the frame it was recorded
  // after, not the next.
  struct Mark {
    u64 index = 0;
    Moment begin;
    u32 at = 0;
  };
  Vector<Mark> marks;
  marks.reserve(frames.size());
  for (u32 i = 0; i < frames.size(); ++i)
    marks.push_back({frames[i].index, frames[i].begin(), i});
  const auto mark_before = [](const Mark& a, const Mark& b) {
    return a.index != b.index ? a.index < b.index : before(a.begin, b.begin);
  };
  std::stable_sort(marks.begin(), marks.end(), mark_before);
  for (u64 i = 0; i < events.size(); ++i) {
    const CaptureEvent& e = events[i];
    if (e.kind != profiling::CaptureKind::frame_end) continue;
    const Mark* first = marks.data();
    const Mark* after = std::upper_bound(first, first + marks.size(),
                                         Mark{e.frame, Moment{e.begin_ns, i}, 0}, mark_before);
    if (after == first || (after - 1)->index != e.frame) continue;
    Frame& f = frames[(after - 1)->at];
    if (f.end_ns < 0 ||
        e.begin_ns < f.end_ns) {  // the earliest end, and of two on a tick the first
      f.end_ns = e.begin_ns;
      f.end_seq = i;
    }
  }
  cut = cut_of(events, info);
  if (cut.truncated && !frames.empty() && frames[frames.size() - 1].end_ns < 0) {
    const Frame& last = frames[frames.size() - 1];
    cut.in_frame = true;
    cut.frame = last.index;
    cut.frame_begin_ns = last.begin_ns;
    cut.frame_begin_seq = last.begin_seq;
    frames.pop_back();
  }
  for (u32 i = 0; i < frames.size(); ++i) {
    Frame& f = frames[i];
    const Moment next = i + 1 < frames.size() ? frames[i + 1].begin()
                        : cut.in_frame        ? Moment{cut.frame_begin_ns, cut.frame_begin_seq}
                                              : Moment{info.stopped_ns, k_seq_stop};
    if (f.end_ns < 0 || before(next, f.end())) {
      f.end_ns = next.ns;
      f.end_seq = next.seq;
    }
    if (f.end_ns < f.begin_ns) {  // a stop read before the mark: an empty frame, holding nothing
      f.end_ns = f.begin_ns;
      f.end_seq = f.begin_seq;
    }
  }
  return frames;
}

void append_escaped(std::string& out, std::string_view text) {
  out += '"';
  for (const char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out += c;
        }
    }
  }
  out += '"';
}

void append_u64(std::string& out, u64 v) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%" PRIu64, v);
  out += buf;
}

// Microseconds with nanosecond precision, the trace format's unit.
void append_us(std::string& out, i64 ns) {
  char buf[32];
  const i64 whole = ns / 1000;
  i64 frac = ns % 1000;
  if (frac < 0) frac = -frac;
  std::snprintf(buf, sizeof(buf), "%" PRId64 ".%03" PRId64, whole, frac);
  out += buf;
}

void append_f64(std::string& out, f64 v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.6g", v);
  out += buf;
}

constexpr u32 k_tid_frames = 100000;
constexpr u32 k_tid_gpu = 100001;
constexpr u32 k_tid_cpu = 100002;

}  // namespace

Percentiles percentiles(std::span<f64> values) {
  Percentiles p;
  if (values.empty()) return p;
  std::sort(values.begin(), values.end());
  auto at = [&](f64 q) {
    const f64 rank = q * static_cast<f64>(values.size() - 1);
    const usize lo = static_cast<usize>(rank);
    const usize hi = std::min(lo + 1, values.size() - 1);
    const f64 t = rank - static_cast<f64>(lo);
    return values[lo] + (values[hi] - values[lo]) * t;
  };
  p.median = at(0.5);
  p.p95 = at(0.95);
  p.p99 = at(0.99);
  p.max = values.back();
  f64 sum = 0.0;
  for (const f64 v : values)
    sum += v;
  p.mean = sum / static_cast<f64>(values.size());
  return p;
}

void copy_capture(CaptureCopy& out) {
  out.events.clear();
  out.events.resize(profiling::capture_count() + 64);
  const u32 n = profiling::capture_snapshot(
      std::span<CaptureEvent>(out.events.data(), out.events.size()), out.info);
  out.events.resize(n);
  out.thread_names.clear();
  // Each name whole or empty, never torn by its thread naming itself meanwhile (profiling.md,
  // "Thread names").
  char name[profiling::k_capture_thread_name_bytes];
  for (u32 t = 0; t < out.info.threads; ++t) {
    profiling::capture_thread_name(t, name);
    out.thread_names.push_back(std::string(name));
  }
}

FrameReport build_report(std::span<const CaptureEvent> events, const CaptureInfo& info,
                         const ReportOptions& options) {
  FrameReport report;
  report.events = events.size();
  report.dropped_events = info.dropped;
  report.threads = info.threads;
  report.capture_ms = static_cast<f64>(info.stopped_ns) * k_ms_per_ns;
  report.capture_running = info.running;
  report.frame.name = "frame";

  Cut cut;
  Vector<Frame> all = frames_of(events, info, cut);
  report.truncated = cut.truncated;
  report.truncated_in_frame = cut.in_frame;
  report.truncated_frame = cut.frame;
  report.truncated_ms = static_cast<f64>(cut.at_ns) * k_ms_per_ns;
  Vector<Frame> frames;
  const u32 first = options.window_frames != 0 && all.size() > options.window_frames
                        ? all.size() - options.window_frames
                        : 0;
  for (u32 i = first; i < all.size(); ++i)
    frames.push_back(all[i]);
  const u32 n = frames.size();
  report.frames = n;
  if (n != 0) {
    report.first_frame = frames[0].index;
    report.last_frame = frames[n - 1].index;
    report.window_ms = static_cast<f64>(frames[n - 1].end_ns - frames[0].begin_ns) * k_ms_per_ns;
  }
  // The frames near the fill are kept but marked (profiler.md, "A capture that filled"): a zone
  // stamped before such a frame's end may have lost the last slot to a later stamp.
  if (cut.truncated && info.full_ns >= 0) {
    const i64 from = cut.at_ns - k_partial_stretch_ns;
    for (const Frame& f : frames) {
      if (f.end_ns < from) continue;
      if (report.partial_frames == 0) report.partial_first_frame = f.index;
      ++report.partial_frames;
    }
  }

  Accumulators gpu, cpu, zones;
  Vector<u8> gpu_measured, cpu_measured;
  gpu_measured.resize(n, 0);
  cpu_measured.resize(n, 0);
  Vector<f64> frame_ms;
  for (const Frame& f : frames)
    frame_ms.push_back(static_cast<f64>(f.end_ns - f.begin_ns) * k_ms_per_ns);
  const FrameIndex by_index(frames);

  // In a capture that filled, each value track's last measured frame may have lost part of its
  // burst of values (a frame's GPU passes are recorded one after another when its slot comes back),
  // so it counts as unmeasured on that track: the frame whose value was recorded last.
  bool partial[2] = {false, false};
  u64 partial_frame[2] = {0, 0};
  if (cut.truncated) {
    i64 latest[2] = {-1, -1};
    for (const CaptureEvent& e : events) {
      if (e.kind != profiling::CaptureKind::value || !usable_ms(e.ms)) continue;
      const u32 t = e.track == profiling::CaptureTrack::gpu ? 0u : 1u;
      if (e.begin_ns >= latest[t]) {
        latest[t] = e.begin_ns;
        partial[t] = true;
        partial_frame[t] = e.frame;
      }
    }
  }

  for (u64 i = 0; i < events.size(); ++i) {
    const CaptureEvent& e = events[i];
    if (e.kind == profiling::CaptureKind::zone) {
      // A zone that began in the frame cut off, or after the buffer filled, belongs to no whole
      // frame and is not counted, inside a frame or outside. "In the frame cut off" is at or after
      // its mark by time and then by recording: the last whole frame's last zone can carry the
      // stamp of the mark that follows it. And a recorded zone on the tick the buffer filled was
      // stamped before the fill (every recorded event was), so only one after it is left out.
      const Moment began{e.begin_ns, i};
      if (cut.truncated &&
          (cut.in_frame ? !before(began, Moment{cut.frame_begin_ns, cut.frame_begin_seq})
                        : e.begin_ns > cut.at_ns))
        continue;
      const u32 f = frame_at(frames, began);
      Accumulator& a = find_or_add(zones, e.name, n);
      const f64 ms = static_cast<f64>(e.duration_ns()) * k_ms_per_ns;
      if (f == ~0u) {
        ++a.outside_count;
        a.outside_ms += ms;
      } else {
        ++a.count;
        a.sums[f] += ms;
        a.seen[f] = 1;
      }
    } else if (e.kind == profiling::CaptureKind::value) {
      if (!usable_ms(e.ms)) {
        ++report.invalid_values;
        continue;
      }
      const bool on_gpu = e.track == profiling::CaptureTrack::gpu;
      const u32 t = on_gpu ? 0u : 1u;
      if (partial[t] && e.frame == partial_frame[t]) continue;
      const u32 f = by_index.find(e.frame);
      if (f == ~0u) continue;  // a frame outside the window, or the frame cut off
      Accumulator& a = find_or_add(on_gpu ? gpu : cpu, e.name, n);
      ++a.count;
      a.sums[f] += e.ms;
      a.seen[f] = 1;
      (on_gpu ? gpu_measured : cpu_measured)[f] = 1;
    }
  }
  for (u32 f = 0; f < n; ++f) {
    report.gpu_frames += gpu_measured[f];
    report.cpu_frames += cpu_measured[f];
  }

  {
    SeriesStats& s = report.frame;
    s.frames = n;
    s.frames_seen = n;
    s.count = n;
    for (const f64 v : frame_ms)
      s.total_ms += v;
    const Percentiles p = percentiles(std::span<f64>(frame_ms.data(), frame_ms.size()));
    s.median_ms = p.median;
    s.p95_ms = p.p95;
    s.p99_ms = p.p99;
    s.max_ms = p.max;
    s.mean_ms = p.mean;
  }
  summarize(gpu.list, &gpu_measured, n, options.max_series, report.gpu, report.series_dropped);
  summarize(cpu.list, &cpu_measured, n, options.max_series, report.cpu, report.series_dropped);
  summarize(zones.list, nullptr, n, options.max_series, report.zones, report.series_dropped);
  return report;
}

std::string chrome_trace_json(const CaptureCopy& capture) {
  const std::span<const CaptureEvent> events(capture.events.data(), capture.events.size());
  std::string out;
  out.reserve(256 + events.size() * 120);
  out += "{\"traceEvents\":[\n";
  bool first = true;
  auto sep = [&] {
    if (!first) out += ",\n";
    first = false;
  };
  auto thread_meta = [&](u32 tid, std::string_view name) {
    sep();
    out += "{\"ph\":\"M\",\"name\":\"thread_name\",\"pid\":1,\"tid\":";
    append_u64(out, tid);
    out += ",\"args\":{\"name\":";
    append_escaped(out, name);
    out += "}}";
  };
  sep();
  out += "{\"ph\":\"M\",\"name\":\"process_name\",\"pid\":1,\"args\":{\"name\":\"engine\"}}";
  for (u32 t = 0; t < capture.info.threads; ++t) {
    const bool named = t < capture.thread_names.size() && !capture.thread_names[t].empty();
    thread_meta(t, named ? std::string_view(capture.thread_names[t])
                         : std::string_view(t == 0 ? "first thread" : "thread"));
  }
  thread_meta(k_tid_frames, "frames");
  thread_meta(k_tid_gpu, "GPU passes (durations laid end to end from the frame's mark)");
  thread_meta(k_tid_cpu, "CPU timers (durations laid end to end from the frame's mark)");

  for (const CaptureEvent& e : events) {
    if (e.kind != profiling::CaptureKind::zone) continue;
    sep();
    out += "{\"ph\":\"X\",\"cat\":\"zone\",\"name\":";
    append_escaped(out, e.name);
    out += ",\"pid\":1,\"tid\":";
    append_u64(out, e.thread);
    out += ",\"ts\":";
    append_us(out, e.begin_ns);
    out += ",\"dur\":";
    append_us(out, e.duration_ns());
    out += "}";
  }
  Cut cut;
  const Vector<Frame> frames = frames_of(events, capture.info, cut);
  for (const Frame& f : frames) {
    sep();
    out += "{\"ph\":\"X\",\"cat\":\"frame\",\"name\":\"frame ";
    append_u64(out, f.index);
    out += "\",\"pid\":1,\"tid\":";
    append_u64(out, k_tid_frames);
    out += ",\"ts\":";
    append_us(out, f.begin_ns);
    out += ",\"dur\":";
    append_us(out, f.end_ns - f.begin_ns);
    out += ",\"args\":{\"frame\":";
    append_u64(out, f.index);
    out += "}}";
  }
  // Values: each frame's laid end to end from its mark, per track, in recorded order. A value
  // whose frame has no mark starts from when it was recorded. A nested value (R408: a resolve
  // class's zone, `CaptureEvent::depth` 1) is laid inside the last value one level up, end to end
  // with its siblings from that value's start, and moves no cursor of the levels above it, so the
  // track's top level still sums to the frame's.
  static constexpr u32 k_trace_depths = 8;
  struct Cursor {
    u64 frame = 0;
    i64 at_ns = 0;
    i64 inner_ns[k_trace_depths] = {};  // where the next value of depth d + 1 goes
  };
  const FrameIndex by_index(frames);
  Vector<Cursor> marked[2];    // by frame position: where the frame's next value goes
  Vector<Cursor> unmarked[2];  // values of a frame with no mark: few, so a walk
  for (u32 t = 0; t < 2; ++t) {
    marked[t].resize(frames.size());
    for (u32 f = 0; f < frames.size(); ++f)
      marked[t][f] = {frames[f].index, frames[f].begin_ns, {}};
  }
  for (const CaptureEvent& e : events) {
    if (e.kind != profiling::CaptureKind::value) continue;
    if (!usable_ms(e.ms)) continue;  // not a time: counted in the report, never drawn
    const u32 track = e.track == profiling::CaptureTrack::gpu ? 0u : 1u;
    Cursor* cursor = nullptr;
    const u32 f = by_index.find(e.frame);
    if (f != ~0u) {
      cursor = &marked[track][f];
    } else {
      for (Cursor& c : unmarked[track])
        if (c.frame == e.frame) cursor = &c;
      if (cursor == nullptr) cursor = &unmarked[track].push_back({e.frame, e.begin_ns, {}});
    }
    const i64 dur_ns = static_cast<i64>(e.ms * 1e6 + 0.5);
    // Where it goes: the top level's cursor, or the next place inside its holder; past the depths
    // the trace keeps, the deepest it keeps.
    const u32 depth = e.depth < k_trace_depths ? e.depth : k_trace_depths - 1;
    i64& at_ns = depth == 0 ? cursor->at_ns : cursor->inner_ns[depth - 1];
    const i64 begin_ns = at_ns;
    sep();
    out += track == 0 ? "{\"ph\":\"X\",\"cat\":\"gpu\",\"name\":"
                      : "{\"ph\":\"X\",\"cat\":\"cpu\",\"name\":";
    append_escaped(out, e.name);
    out += ",\"pid\":1,\"tid\":";
    append_u64(out, track == 0 ? k_tid_gpu : k_tid_cpu);
    out += ",\"ts\":";
    append_us(out, begin_ns);
    out += ",\"dur\":";
    append_us(out, dur_ns);
    out += ",\"args\":{\"frame\":";
    append_u64(out, e.frame);
    out += ",\"ms\":";
    append_f64(out, e.ms);
    out += "}}";
    at_ns += dur_ns;
    if (depth < k_trace_depths - 1)
      cursor->inner_ns[depth] = begin_ns;  // its own start its children's
  }
  out += "\n],\"displayTimeUnit\":\"ms\",\"otherData\":{\"format\":\"engine.frame_capture.v1\",";
  out += "\"capture_ms\":";
  append_f64(out, static_cast<f64>(capture.info.stopped_ns) * k_ms_per_ns);
  out += ",\"dropped_events\":";
  append_u64(out, capture.info.dropped);
  out += ",\"truncated\":";
  out += cut.truncated ? "true" : "false";
  if (cut.truncated) {
    out += ",\"truncated_ms\":";
    append_f64(out, static_cast<f64>(cut.at_ns) * k_ms_per_ns);
  }
  if (cut.in_frame) {
    out += ",\"truncated_frame\":";
    append_u64(out, cut.frame);
  }
  out += ",\"running\":";
  out += capture.info.running ? "true" : "false";
  out += "}}\n";
  return out;
}

bool write_chrome_trace(const CaptureCopy& capture, const std::string& path, std::string* error) {
  const std::string text = chrome_trace_json(capture);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    if (error != nullptr) *error = "cannot open " + path + " for writing";
    return false;
  }
  file.write(text.data(), static_cast<std::streamsize>(text.size()));
  file.close();
  if (!file) {
    if (error != nullptr) *error = "cannot write " + path;
    return false;
  }
  return true;
}

}  // namespace engine::profiler
