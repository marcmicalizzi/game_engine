#pragma once

// Hearing: which listeners heard a sound, and how loud (plan 05 §5.15; docs/subsystems/
// perception.md; the numbers' sources are docs/experiments/perception-hearing.md).
//
// **The model.** A sound has a place, a level one metre from its source and a budget, the longest
// path it is followed along. It reaches a listener along the shortest path over the navigation
// region graph (`nav::RegionGraph`), so a wall between two regions with no way through is silence
// and a doorway far off is a long way round. A wall inside one region is not seen at all, and
// ground nobody can walk blocks as a wall does (perception.md, "What the graph cannot say").
// What arrives is the level less three losses, all of the path:
//
//   spreading   20 log10 of the path in metres: 6.02 dB a doubling of distance, a point source in
//               the open; nothing inside the first metre
//   the air     a constant a kilometre (ISO 9613-1's pure tone coefficient at 1 kHz by default)
//   openings    a constant for each edge of the path the graph shows to be a link and not a tile
//               border (`is_opening`): a door or a breach between two rooms
//
// **Units are integers.** A level is hundredths of a decibel, a length is centimetres, and every
// float the graph hands over (a centroid, a position) is rounded to centimetres once, by
// `to_cm`. The spreading law is a table built with `engine::det::log`, never the C library, so a
// heard set and its loudness are the same bytes from every compiler, given the same tiles.
//
// **Where the path is measured.** Inside the source's own region the straight distance from the
// source to the listener is used. Beyond it the path is centroid to centroid from the source's
// region to the listener's, which does not read where in their regions the two stand: the graph's
// public accessors give a neighbour's centroid and not the portal a traveller crosses at. Between
// neighbouring regions that is an error of up to the two stand-offs from the centroids, largest
// for a source and a listener close together across a border (a case measures it); and since a
// tile joins its four side neighbours only, a path on the diagonal is up to sqrt(2) too long at
// any range. **A budget shorter than the way between two centroids (64 m in open 64 m tiles) is
// heard by nobody outside the source's region**, however near (perception.md, "The model").
//
// **The flood is bounded twice.** By the event's budget (no region farther than it is entered)
// and by `HearingConfig::max_visits`, a cap on the regions a flood settles. A flood that stops at
// its cap says so (`HearingResult::capped`): the regions it did not reach are unheard. A flood
// that stops at its budget is not capped, and its listeners out of reach are counted in `unheard`.
// An event's cost is the regions inside its budget, never the world's size.
//
// **Ties.** Regions are settled in order of (path length, openings crossed, tile, component), a
// total order that names a region by what it is and not by its index in the graph, because an
// index depends on the order tiles streamed in. So the regions a capped flood reached, and every
// loudness, are a function of the graph's content and the event alone.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/nav/region_graph.h>

#include <schemas/perception.h>
#include <span>

namespace engine::perception {

/// LOD tiers whose listeners are asked, one bit per tier, bit 0 is LOD0 (ADR-0010, plan 05 §5.4):
/// LOD0 and LOD1. A listener at a farther tier is summarized, not simulated, and is not asked.
inline constexpr u32 k_lod_tiers = 0b0011u;

/// A point in whole centimetres: the one form distances are taken in.
struct PointCm {
  i64 x = 0;
  i64 y = 0;
  i64 z = 0;
  constexpr bool operator==(const PointCm&) const noexcept = default;
};

/// Metres to whole centimetres, half away from zero, clamped to +-2^30 cm (10,737 km) so three
/// squared differences fit 64 bits. The one place a float becomes a length. NaN reads as zero;
/// `Hearing::resolve` refuses a source that is not finite before it gets here.
i64 to_cm(f32 metres) noexcept;
PointCm to_cm(Vec3 point) noexcept;
/// The straight distance in whole centimetres, rounded down: an integer square root, exact.
i64 distance_cm(const PointCm& a, const PointCm& b) noexcept;

/// A sound, in the navigation mesh's frame.
struct SoundSource {
  Vec3 position{};
  i32 loudness_cdb = 0;  // the level 1 m from the source, hundredths of a decibel
  i32 budget_cm = 0;     // the longest path it is followed along, centimetres
};

/// The bus's event in the frame the region graph was built in: `nav_origin` is the world point
/// the navigation mesh's own origin stands at.
SoundSource source_from(const Sound& sound, WorldPos nav_origin) noexcept;

/// One who may hear. `region` is the caller's, from `nav::RegionGraph::find_region(position)`;
/// `nav::k_invalid_region`, or an index the graph no longer holds, is a listener on no region.
struct Listener {
  u64 id = 0;
  Vec3 position{};  // read only when the listener stands in the source's own region
  u32 region = nav::k_invalid_region;
  i32 threshold_cdb = 0;  // heard at this level or louder; 0 is a level of 0 dB, not "none"
  u8 tier = 0;            // its LOD tier (plan 05 §5.4)
};

/// One listener that heard the sound.
struct Heard {
  u64 listener = 0;
  i32 loudness_cdb = 0;  // the level that arrived
  i32 path_cm = 0;       // the path it arrived along
  constexpr bool operator==(const Heard&) const noexcept = default;
};

struct HearingConfig {
  /// Regions a flood settles before it stops and says so (`perception.hearing.max_visits`). 256:
  /// a bound on the cost, chosen, from no source.
  u32 max_visits = 256;
  /// The air's absorption, hundredths of a decibel a kilometre. 498: ISO 9613-1's pure tone
  /// coefficient at 1 kHz, 20 C and 70 % (`perception.hearing.absorption_cdb_per_km`), computed
  /// from the equations as a page that reproduces them gives them; the standard was not read.
  i32 absorption_cdb_per_km = 498;
  /// The loss at each opening crossed, hundredths of a decibel
  /// (`perception.hearing.opening_loss_cdb`). 1000: a choice, known from search excerpts only
  /// (no source behind it was opened) and waiting for a source that someone opens; the grounding
  /// page says which excerpts.
  i32 opening_loss_cdb = 1000;
  /// Tiers whose listeners are asked, one bit each.
  u32 lod_tiers = k_lod_tiers;
};

/// The config a host starts from: the defaults above with the tunables' values.
HearingConfig config_from_tunables();

/// Why an event was not resolved.
enum class Refusal : u8 {
  None = 0,
  SourceNotFinite = 1,   // a NaN or an infinity in the source's position
  SourceOnNoRegion = 2,  // the source's tile is not resident
};

/// What one event did. Every listener handed in is counted exactly once: `heard`, `unheard`,
/// `not_asked` or `on_no_region`. A refused event counts nobody: the four are zero.
struct HearingResult {
  u32 visited = 0;       // regions the flood settled, the source's own included; <= max_visits
  u32 heard = 0;         // entries appended to the caller's vector
  u32 unheard = 0;       // asked, placed, and under their threshold or out of the flood's reach
  u32 not_asked = 0;     // at a tier `lod_tiers` leaves out
  u32 on_no_region = 0;  // their region is invalid or no longer in the graph
  Refusal refusal = Refusal::None;
  bool capped = false;  // the flood stopped at `max_visits` with regions inside the budget left
};

/// Whether the edge between two regions is an opening the model charges `opening_loss_cdb` for.
/// True when the graph itself shows the edge is an off-mesh link: its two regions are components
/// of one tile (which no border joins) or lie in tiles that share no border. A border edge between
/// neighbouring tiles is never charged, since open ground crosses one every tile; a link between
/// neighbouring tiles is not told apart from that border and is not charged either.
bool is_opening(const nav::RegionNode& a, const nav::RegionNode& b) noexcept;

class Hearing {
 public:
  explicit Hearing(const HearingConfig& config = {});
  ~Hearing() = default;
  ENGINE_NON_COPYABLE(Hearing);

  const HearingConfig& config() const noexcept { return config_; }

  /// Resolves one sound against `listeners`, appending those that heard it to `out` in order of
  /// listener id (then loudness, then path, for a caller that handed in one id twice). `out` is
  /// not cleared. With no listener to ask the flood is not run.
  ///
  /// A source that is not finite or stands on no region is refused (`HearingResult::refusal`):
  /// nobody hears it. A listener on no region is unheard and counted.
  HearingResult resolve(const nav::RegionGraph& graph, const SoundSource& source,
                        std::span<const Listener> listeners, Vector<Heard>& out);

  /// 20 log10(path / 1 m) in hundredths of a decibel; 0 at a metre and nearer.
  i32 spreading_cdb(i64 path_cm) const noexcept;
  /// The air's share over a path.
  i32 absorption_cdb(i64 path_cm) const noexcept;
  /// What is left of `loudness_cdb` after a path with `openings` openings in it.
  i32 level_after(i32 loudness_cdb, i64 path_cm, u32 openings) const noexcept;

  /// Whether a listener at `tier` is asked.
  bool asks(u8 tier) const noexcept { return tier < 32 && ((config_.lod_tiers >> tier) & 1u); }

 private:
  struct Frontier {
    i64 cost = 0;
    u32 openings = 0;
    u32 node = 0;
  };
  struct Reach {
    u64 stamp = 0;  // the flood that last reached it
    i64 cost = 0;   // the shortest path found to its centroid, centimetres
    u32 openings = 0;
    u32 settled = 0;  // 1 once the path is final
  };

  void flood(const nav::RegionGraph& graph, u32 start, i64 budget_cm, HearingResult& result);

  HearingConfig config_;
  // log2-spaced table of 20 log10: 256 steps an octave, in 2^-16 of a hundredth of a decibel.
  i32 octave_[257] = {};
  // Scratch, `reach_` indexed by region and stamped by flood, so a flood clears nothing and
  // allocates nothing once `reach_` has the graph's length and `heap_` its longest frontier.
  Vector<Reach> reach_;
  Vector<Frontier> heap_;
  u64 epoch_ = 0;
};

/// Folds one resolved event into a running hash: the source rounded to centimetres, its loudness
/// and budget, whether it was refused or capped, and every listener that heard it with the level
/// and the path. This is what enters the sim hash (plan 05 §5.15).
u64 hash_heard(u64 seed, const SoundSource& source, const HearingResult& result,
               std::span<const Heard> heard) noexcept;

}  // namespace engine::perception
