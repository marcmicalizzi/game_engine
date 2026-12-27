// The bus low-pass and the order submixes fold in (submix.h; docs/subsystems/audio.md, "Submixes
// and the bus low-pass").

#include <core/base/macros.h>
#include <core/math/deterministic.h>
#include <domain/audio/format.h>
#include <domain/audio/submix.h>

#include <cfloat>
#include <cmath>
#include <immintrin.h>

namespace engine::audio {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;
constexpr f64 k_sqrt2 = 1.41421356237309504880;

// Under `k_rest` both states are nothing: 600 dB below full scale. `k_floor` is for one state
// beside a live one, and lies between two needs: it is far enough above the smallest normal f32
// (1.2e-38) that its product with the smallest coefficient (g at 20 Hz, 1.3e-3) is normal too, and
// far enough below `k_rest` that what a state at `k_rest` gives the other in a frame (2 g of it,
// 2.6e-33) is not taken away, which would leave a 20 Hz tail hanging just above rest.
constexpr f32 k_rest = 1.0e-30f;
constexpr f32 k_floor = 1.0e-34f;

// A lane a channel: SSE is in both CPU baselines (ADR-0031), and every lane does the operations a
// scalar loop would, in the same order, so the lanes decide nothing about the bytes. The filter is
// a chain through its own states that nothing shortens, so a frame's channels are what is worth
// doing side by side, and a wide layout's registers are stepped in one loop so that their chains
// overlap.
template <u32 N>
ENGINE_FORCE_INLINE __m128 load_channels(const f32* p) noexcept {
  static_assert(N == 1 || N == 2 || N == 4);
  if constexpr (N == 4) {
    return _mm_loadu_ps(p);
  } else if constexpr (N == 2) {
    return _mm_setr_ps(p[0], p[1], 0.0f, 0.0f);
  } else {
    return _mm_set_ss(p[0]);
  }
}

template <u32 N>
ENGINE_FORCE_INLINE void store_channels(f32* p, __m128 v) noexcept {
  if constexpr (N == 4) {
    _mm_storeu_ps(p, v);
  } else {
    _mm_store_ss(p, v);
    if constexpr (N == 2) _mm_store_ss(p + 1, _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)));
  }
}

struct Constants {
  __m128 g;
  __m128 a;
  __m128 sign;
  __m128 rest;
  __m128 smallest;
  __m128 largest;
};

// One frame of N channels at `at`, in place, and the states the next one starts from.
template <u32 N>
ENGINE_FORCE_INLINE void step_channels(const Constants& c, f32* at, __m128& p1,
                                       __m128& p2) noexcept {
  const __m128 x = load_channels<N>(at);
  const __m128 v1 = _mm_mul_ps(c.a, _mm_add_ps(p1, _mm_mul_ps(c.g, _mm_sub_ps(x, p2))));
  const __m128 v2 = _mm_add_ps(p2, _mm_mul_ps(c.g, v1));
  store_channels<N>(at, v2);
  const __m128 q1 = _mm_sub_ps(_mm_add_ps(v1, v1), p1);
  const __m128 q2 = _mm_sub_ps(_mm_add_ps(v2, v2), p2);
  // What is kept of them (submix.h). A comparison with a NaN is false, so `numbers` refuses one as
  // it refuses an infinity.
  const __m128 m1 = _mm_andnot_ps(c.sign, q1);
  const __m128 m2 = _mm_andnot_ps(c.sign, q2);
  const __m128 live = _mm_or_ps(_mm_cmpge_ps(m1, c.rest), _mm_cmpge_ps(m2, c.rest));
  const __m128 numbers = _mm_and_ps(_mm_cmple_ps(m1, c.largest), _mm_cmple_ps(m2, c.largest));
  const __m128 keep = _mm_and_ps(live, numbers);
  p1 = _mm_and_ps(q1, _mm_and_ps(keep, _mm_cmpge_ps(m1, c.smallest)));
  p2 = _mm_and_ps(q2, _mm_and_ps(keep, _mm_cmpge_ps(m2, c.smallest)));
}

// `Fours` registers of four channels and one of `Rest` (0, 1 or 2), from the first channel at
// `samples`, whose frames are `stride` apart.
template <u32 Fours, u32 Rest>
void run_channels(const BusLowpass& filter, f32* samples, u32 stride, u32 frames, f32* s1,
                  f32* s2) noexcept {
  constexpr u32 k_registers = Fours + (Rest != 0 ? 1u : 0u);
  const Constants c{_mm_set1_ps(filter.g), _mm_set1_ps(filter.a), _mm_set1_ps(-0.0f),
                    _mm_set1_ps(k_rest),   _mm_set1_ps(k_floor),  _mm_set1_ps(FLT_MAX)};
  __m128 p1[k_registers];
  __m128 p2[k_registers];
  if constexpr (Fours != 0) {
    for (u32 k = 0; k < Fours; ++k) {
      p1[k] = load_channels<4>(s1 + k * 4u);
      p2[k] = load_channels<4>(s2 + k * 4u);
    }
  }
  if constexpr (Rest != 0) {
    p1[Fours] = load_channels<Rest>(s1 + Fours * 4u);
    p2[Fours] = load_channels<Rest>(s2 + Fours * 4u);
  }
  for (u32 f = 0; f < frames; ++f) {
    f32* at = samples + static_cast<usize>(f) * stride;
    if constexpr (Fours != 0) {
      for (u32 k = 0; k < Fours; ++k)
        step_channels<4>(c, at + k * 4u, p1[k], p2[k]);
    }
    if constexpr (Rest != 0) step_channels<Rest>(c, at + Fours * 4u, p1[Fours], p2[Fours]);
  }
  if constexpr (Fours != 0) {
    for (u32 k = 0; k < Fours; ++k) {
      store_channels<4>(s1 + k * 4u, p1[k]);
      store_channels<4>(s2 + k * 4u, p2[k]);
    }
  }
  if constexpr (Rest != 0) {
    store_channels<Rest>(s1 + Fours * 4u, p1[Fours]);
    store_channels<Rest>(s2 + Fours * 4u, p2[Fours]);
  }
}
}  // namespace

BusLowpass bus_lowpass(f32 corner_hz) noexcept {
  if (!std::isfinite(corner_hz) || corner_hz <= 0.0f) return BusLowpass{};
  f32 held = corner_hz < k_bus_lowpass_min_hz ? k_bus_lowpass_min_hz : corner_hz;
  if (held > k_bus_lowpass_max_hz) held = k_bus_lowpass_max_hz;
  const f64 half = k_pi * static_cast<f64>(held) / static_cast<f64>(k_sample_rate);
  BusLowpass filter;
  filter.g = static_cast<f32>(det::sin(half) / det::cos(half));
  // From the g that will be used, so that the pair is one filter and not two roundings of one.
  const f64 g = static_cast<f64>(filter.g);
  filter.a = static_cast<f32>(1.0 / (1.0 + g * (g + k_sqrt2)));
  return filter;
}

bool bus_lowpass_run(const BusLowpass& filter, f32* samples, u32 channels, u32 frames, f32* s1,
                     f32* s2) noexcept {
  switch (channels) {  // the layouts' widths (format.h)
    case 1: run_channels<0, 1>(filter, samples, 1, frames, s1, s2); break;
    case 2: run_channels<0, 2>(filter, samples, 2, frames, s1, s2); break;
    case 4: run_channels<1, 0>(filter, samples, 4, frames, s1, s2); break;
    case 6: run_channels<1, 2>(filter, samples, 6, frames, s1, s2); break;
    case 8: run_channels<2, 0>(filter, samples, 8, frames, s1, s2); break;
    case 12: run_channels<3, 0>(filter, samples, 12, frames, s1, s2); break;
    default:
      for (u32 c = 0; c < channels; ++c)
        run_channels<0, 1>(filter, samples + c, channels, frames, s1 + c, s2 + c);
      break;
  }
  bool ringing = false;
  for (u32 i = 0; i < channels; ++i)
    ringing = ringing || s1[i] != 0.0f || s2[i] != 0.0f;
  return ringing;
}

bool bus_fold_order(u32 buses, std::span<const BusEdge> edges, Vector<u8>& order) {
  order.clear();
  if (buses > 256u) return false;
  Vector<u32> waiting;  // feeders of a bus not yet in the order; a bus in it is marked done
  waiting.resize_exact(buses, 0u);
  for (const BusEdge& e : edges) {
    if (e.from >= buses || e.to >= buses) return false;
    ++waiting[e.to];
  }
  constexpr u32 k_done = 0xFFFF'FFFFu;
  order.reserve(buses);
  while (order.size() < buses) {
    u32 next = buses;
    for (u32 b = buses; b-- > 0u;) {
      if (waiting[b] == 0u) {
        next = b;
        break;
      }
    }
    if (next == buses) {
      order.clear();  // every bus left waits for another that is left: a cycle
      return false;
    }
    order.push_back(static_cast<u8>(next));
    waiting[next] = k_done;
    for (const BusEdge& e : edges) {
      if (e.from == next) --waiting[e.to];
    }
  }
  return true;
}

const char* bus_fault_name(BusFault fault) noexcept {
  switch (fault) {
    case BusFault::None: return "none";
    case BusFault::Count: return "bus_count";
    case BusFault::Parent: return "parent_not_an_earlier_bus";
    case BusFault::Cycle: return "cycle";
    case BusFault::Gain: return "gain";
    case BusFault::Mapping: return "mapping";
    case BusFault::Corner: return "lowpass_corner";
    case BusFault::LowpassOffSubmix: return "lowpass_off_a_submix";
  }
  return "unknown";
}

}  // namespace engine::audio
