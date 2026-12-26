#pragma once

// **The trail a walker leaves in the cover** (roadmap W222; docs/experiments/trail-in-cover.md;
// renderer.md, "The field kind"). Grass walked through lies down along the way it was walked and
// stands up again over its cover's time. This is the field that remembers it: a window of cells
// kept round a centre, stamps written into it by what moves through the cover (a place, a radius,
// a direction, a strength, a time), and the frame's words the pool pass reads it by
// (`gfx::FloraFieldFrame::trail_*`; `gfx::TrailCell`, `gfx::trail_lean` its CPU mirror).
//
// - **The CPU's copy is authoritative** and a function of the stamps alone: the same stamps in the
//   same order at the same times write the same bytes, on every compiler (no transcendental is
//   called; the falloff and the blend are products). A cell holds its lean **as stamped** and the
//   tick it was stamped at; the recovery since is the shader's, from the frame's clock, so a cell
//   changes only when it is stamped.
// - **The card's copy follows by rows**: one device-local region per frame place, which the pool
//   pass reads, and one host-visible staging region per place beside it, each with a bit a
//   ring row that says the CPU's row changed since the place was written; a frame writes its
//   place's dirty rows into that staging and copies those rows, and nothing else, into the place's
//   device region in a transfer pass before the pool pass ("trail upload", SceneRenderer). The rows
//   a recording took are dirty again unless the queue accepted that recording (R423).
// - **The window moves without a copy**: a cell's place in the ring is its lattice index modulo
//   the side, so moving the window changes its corner and clears only the rows and columns that
//   left it (they are the ones the new ground takes). A trail inside both windows stays where it
//   was, byte for byte.
// - **Absent free**: with `renderer.trail.enabled` off at load the pool pass, its allocator and the
//   chain's records run the base's modules, byte for byte, and nothing here is allocated or read;
//   on, the `_trail` modules run, and nothing is allocated until the first stamp; once every stamp
//   has recovered the block's trail words are zero again.
// - **What a save keeps**: the window's corner and side, the cell width, the ring's cells and the
//   clock's tick they are counted on. The stamps themselves are not kept: the cells are the state.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/flora_motion.h>
#include <domain/gfx/resources.h>

#include <span>

namespace engine::renderer {

struct FrameFlora;

// The field's shape and its cover's response, read from the `renderer.trail.*` tunables.
struct TrailConfig {
  f32 cell_m = 0.25f;             // a cell's width, metres
  u32 side = 512;                 // cells a side, a power of two: 128 m at 0.25 m
  f32 angle = 1.2f;               // radians a blade laid the whole way lies at from upright
  f32 pass = 0.6f;                // the share of the way down one pass of a walker lays the blades
  f32 rebound = 0.35f;            // the share of a lean that springs back within `rebound_s`
  f64 rebound_s = 30.0;           // world seconds
  f64 recovery_s = 4.0 * 3600.0;  // world seconds for the rest to stand up again
  f32 radius_m = 0.3f;            // an eye's stamps' radius (a walker's is its capsule's)
  f32 step_m = 0.25f;             // metres of travel between a walker's stamps
};
TrailConfig trail_config_from_tunables() noexcept;
// `renderer.trail.enabled`: off, the default, nothing stamps and nothing is allocated.
bool trail_enabled_tunable() noexcept;
// `renderer.trail.eye_stamps`: a frame with no walker stamps under its eye, as a walker would (a
// `--camera-path` flight's trail).
bool trail_eye_stamps_tunable() noexcept;

// One stamp: where (its centre's ground point; the field is in the ground plane), its radius, the
// way the blades are pushed (x, z; any length, normalized here), how far one stamp lays them
// (0..1 at its centre, falling to 0 at its radius), and when (the world clock).
struct TrailStamp {
  WorldPos at{};
  Vec2 direction{1.0f, 0.0f};
  f32 radius_m = 0.3f;
  f32 strength = 0.5f;
  f64 time_s = 0.0;
};

u32 trail_tick(f64 time_s) noexcept;  // the world clock in gfx::k_trail_ticks_per_s ticks

class TrailField {
 public:
  TrailField() = default;
  explicit TrailField(const TrailConfig& config) noexcept : config_(config) {}

  const TrailConfig& config() const noexcept { return config_; }
  // **The engine's own call**: writes one stamp. The first allocates the ring and centres the
  // window on it; a stamp outside the window writes what of it is inside.
  void stamp(const TrailStamp& stamp);
  // Moves the window so that `centre` is within its middle half (the window's corner changes by
  // whole cells; the rows and columns that leave are cleared). Nothing before the first stamp.
  void follow(const WorldPos& centre);

  bool allocated() const noexcept { return !cells_.empty(); }
  // Whether anything stamped has not recovered by `time_s`.
  bool active(f64 time_s) const noexcept;
  u64 host_bytes() const noexcept { return cells_.size() * sizeof(gfx::TrailCell); }
  const gfx::TrailCell* cells() const noexcept { return cells_.data(); }
  i32 corner_i() const noexcept { return corner_[0]; }
  i32 corner_j() const noexcept { return corner_[1]; }
  u32 stamps() const noexcept { return stamps_; }

  // The block's trail words for a frame whose eye is `eye`, the ring at `address` on the card.
  // An inactive field (or address 0) writes zeros.
  void frame_words(const WorldEye& eye, f64 time_s, u64 address,
                   gfx::FloraFieldFrame& out) const noexcept;

  // The rows of the ring a region has not taken since they changed. `slots` regions, set by the
  // first stamp; `take_dirty` hands each dirty row of `slot` to `copy(row)`, ascending, and clears
  // it. **What it took is owed until it is told it was committed** (R423): the rows' copy to the
  // card is a pass of the recording that took them, so when that recording fails, or the queue
  // refuses it, they never go up. A take that finds the rows of the take before it still owed
  // marks them dirty again, in the region they were taken from, before it takes its own.
  void set_slots(u32 slots) { slots_ = slots; }
  void commit_taken() noexcept { owed_ = false; }  // the recording of the last take was accepted
  template <typename Copy>
  u32 take_dirty(u32 slot, Copy&& copy) {
    u32 rows = 0;
    const u32 words = (config_.side + 63) / 64;
    if (slot >= slots_ || dirty_.size() < u64{slots_} * words) return 0;
    owe_taken();
    taken_slot_ = slot;
    owed_ = true;
    for (u32 w = 0; w < words; ++w) {
      u64 bits = dirty_[u64{slot} * words + w];
      dirty_[u64{slot} * words + w] = 0;
      taken_[w] = bits;
      while (bits != 0) {
        u32 b = 0;
        while (((bits >> b) & 1u) == 0)
          ++b;
        bits &= ~(u64{1} << b);
        copy(w * 64 + b);
        ++rows;
      }
    }
    return rows;
  }

 private:
  void allocate(const WorldPos& centre);
  void clear_ring_row(u32 row);
  void clear_ring_column(u32 column);
  void mark_row(u32 row);
  void owe_taken() noexcept;  // the last take's rows dirty again, unless it was committed

  TrailConfig config_{};
  Vector<gfx::TrailCell> cells_;  // side * side, the ring: row (j & mask), column (i & mask)
  Vector<u64> dirty_;             // slots * words: a bit per ring row per slot
  Vector<u64> taken_;             // words: the rows the last take took (R423), made with `dirty_`
  i32 corner_[2] = {0, 0};        // the window's low corner, cells on the world's lattice
  u32 slots_ = 1;
  u32 taken_slot_ = 0;  // the region they were taken from
  u32 last_tick_ = 0;
  u32 stamps_ = 0;
  bool owed_ = false;  // the last take's recording has not been committed
};

// **A walker's stamps along its way** (the walker's capsule, or an eye): a stamp every
// `config.step_m` of ground travelled, at the point of the step on the segment from the last
// position, its direction the segment's, its strength the one that lays a point the walker's
// centre passes over to `config.pass` of the way down (docs/experiments/trail-in-cover.md has the
// sum). A walker standing still stamps nothing.
class TrailWalk {
 public:
  // Feeds the walker's ground point at `time_s`; returns the stamps written.
  u32 step(TrailField& field, const WorldPos& at, f32 radius_m, f64 time_s);
  void reset() noexcept { have_ = false; }

 private:
  WorldPos last_{};
  f64 travelled_ = 0.0;
  bool have_ = false;
};

// The strength of one stamp of radius `radius_m` every `step_m` that lays a point on the walker's
// centre line to `pass` of the way down.
f32 trail_stamp_strength(f32 pass, f32 step_m, f32 radius_m) noexcept;

// **What a scene keeps for its trail** (GpuScene's): the field, the walker's and the eye's steps,
// and the card's copy: one device-local region per frame place that the pool pass reads, and a
// host-visible staging region per place the dirty rows go up through.
class TrailState {
 public:
  // **At load, once** (GpuScene, with the scene's frame slots): `renderer.trail.enabled` and the
  // field's shape and response are read here and nowhere after, so the switch, the shader modules
  // (SceneRenderer: the `_trail` three only when on) and the padding agree for the session.
  void arm(bool on, u32 slots);
  bool on() const noexcept { return on_; }
  // The frame's part, called with the frame's field block after the wind's words are in it: the
  // frame's walker on the ground (or, with `renderer.trail.eye_stamps`, its eye) stamps, the window
  // follows the eye, `slot`'s dirty rows are written into the slot's staging and listed as copies
  // (`copies()`), and the block's trail words written. Nothing while the trail is off. False when
  // the card's copy could not be made (the trail is then absent from the frame, and the log says
  // why once).
  bool frame(const gfx::Device& device, u32 slot, const FrameFlora& flora, const WorldEye& eye,
             f64 world_time_s, gfx::FloraFieldFrame& block);
  // **The recording of the last `frame` was accepted by the queue** (R423; SceneRenderer, beside
  // the frame's place's own commit), so its copies run and its rows are the card's. Not called for
  // a recording that failed or was refused: the next `frame` then takes those rows again.
  void committed() noexcept { field_.commit_taken(); }
  void destroy(const gfx::Device& device) noexcept;
  // The field a host stamps into (configured at `arm`).
  TrailField& field() noexcept { return field_; }
  const TrailField& field() const noexcept { return field_; }
  // This frame's copies from `staging()` into `cells()`, made by the last `frame` (empty when no
  // row changed); the slots' regions are at the same offsets in both.
  std::span<const gfx::BufferCopy> copies() const noexcept {
    return std::span<const gfx::BufferCopy>(copies_.data(), copies_.size());
  }
  const gfx::BufferResource& staging() const noexcept { return staging_; }
  const gfx::BufferResource& cells() const noexcept { return device_; }
  u64 device_bytes() const noexcept { return device_bytes_; }    // device-local, every slot
  u64 staging_bytes() const noexcept { return staging_bytes_; }  // host-visible, every slot
  u64 copied_bytes() const noexcept { return copied_bytes_; }    // the last frame's upload
  // **A field mesh's padding for the trail** (M2): the most a laid blade's vertex moves, at the
  // trail's angle (`flora_padding_at_angle`), which GpuScene pads the field's instances by beside
  // the wind's rung while the trail is on. 0 for a mesh that is not a field's or with it off.
  void set_padding(u32 mesh, f32 padding);
  f32 padding(u32 mesh) const noexcept {
    return on_ && mesh < padding_.size() ? padding_[mesh] : 0.0f;
  }

 private:
  TrailField field_{};
  TrailWalk walker_{};
  TrailWalk eye_{};
  gfx::BufferResource staging_{};
  gfx::BufferResource device_{};
  Vector<gfx::BufferCopy> copies_;  // reserved at the first stamp: a frame allocates nothing
  Vector<f32> padding_;
  u64 device_bytes_ = 0;
  u64 staging_bytes_ = 0;
  u64 copied_bytes_ = 0;
  u32 slots_ = 1;
  bool on_ = false;
  bool failed_ = false;
};

}  // namespace engine::renderer
