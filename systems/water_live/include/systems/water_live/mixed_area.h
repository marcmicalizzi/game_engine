#pragma once

// **A mixed area** (roadmap W252; ADR-0083 decisions 1, 2, 4 and 5; docs/subsystems/water_live.md,
// "A mixed area"): an area of a scene's `live_water` list whose tier is `Mixed` names no water. Its
// water is found from the baked answer: a channel's **live reach** is the run of its stations
// inside the area that the steady solve classes pool-riffle, plane-bed or dune-ripple (a slope
// under 0.03 where the writer gave no class), never past a slope of 0.10; the domain is the area
// cut along the reach's axis at the reach's two end stations; its ends are W251's baked edges,
// placed by the stations' Froude numbers; and the water at tick 0 is the stations' answer laid on
// the cells. Each reach of the list its own domain, awake whole: the tiles that wake and retire,
// and which reach a host wakes, are W253's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>

#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::water_live {

/// ADR-0083 decision 2, as the owner took it: a reach is live when the steady solve classes it
/// under this slope (pool-riffle, plane-bed, dune-ripple)...
inline constexpr f64 k_live_reach_slope = 0.03;
/// ...and never past this one, the slope the equations are derived for, whatever the class says.
inline constexpr f64 k_live_reach_ceiling = 0.10;
/// The most a reach's end stretch may lean from the axis the domain is cut along, degrees: past it
/// the edge would lay the stream's section along its length (as `k_inflow_heading_deg`).
inline constexpr f64 k_mixed_heading_deg = 60.0;

/// What a host says of a mixed area until W254 draws a live reach where a baked one was (ADR-0083
/// decision 6): it keeps its reaches baked and steps nothing.
inline constexpr const char* k_mixed_kept_baked =
    "it keeps its channels' reaches baked, and steps nothing, until the live water draws their "
    "ripples, white water and wet banks (ADR-0083 decision 6; roadmap W254)";

/// Whether station `i` of a solved channel may be live (decision 2): its friction slope under
/// `k_live_reach_ceiling`, and its reach class dune-ripple, pool-riffle or plane-bed (codes 0 to 2)
/// where the writer gave one, or its slope under `k_live_reach_slope` where it did not. A station
/// with no slope is not live.
bool station_live(const scene::WaterChannel& channel, u32 i) noexcept;

/// A mixed area names no water (decision 1(a)): false, with a sentence, for one with boxes, ramps,
/// regions, sources, an edge that is not a wall (W279) or a start body, one whose bed is not the
/// ground, and one whose corner is not on its own cells' grid in the world.
bool check_mixed_area(const scene::LiveWater& area, std::string* error);

/// One channel's live reach inside an area, and the edges its two ends meet (decision 4).
struct MixedReach {
  std::string channel;
  u32 index = 0;  // in the channels it was found in
  u32 first = 0;  // its first and last stations, downstream
  u32 last = 0;
  /// The axis the domain is cut along (0: world x, 1: world z) and whether the water runs towards
  /// its greater end.
  u32 axis = 0;
  bool forward = true;
  /// The station before the first, and the one after the last, is not live (a steep baked reach),
  /// or the last is a fall's lip: the reach ends on a brink.
  bool steep_above = false;
  bool steep_below = false;
  u32 inflow_edge = k_edge_west;  // `EdgeSide`
  u32 outflow_edge = k_edge_east;
  water_state::Edge inflow = water_state::Edge::flux;
  water_state::Edge outflow = water_state::Edge::stage;
  f64 inflow_m3s = 0.0;     // the first station's discharge (a flux edge's)
  f64 outflow_level = 0.0;  // the last station's level, a world height (a stage edge's)
  f64 froude_in = 0.0;      // the two stations' Froude numbers
  f64 froude_out = 0.0;
};

/// The live reaches of `channels` inside `area`'s rectangle, each a run of at least two stations
/// that are live and inside it, in the channels' order and then downstream. Stations alone: no
/// question is asked of the host.
void mixed_reaches(const scene::LiveWater& area, std::span<const scene::WaterChannel> channels,
                   Vector<MixedReach>& out);

/// What the start laid (W252's case reads it).
struct MixedStart {
  u32 wet_cells = 0;
  u32 sections = 0;         // the domain's rows of cells across the reach's axis that hold water
  f64 volume_m3 = 0.0;      // the depth laid, summed
  f64 stations_m3 = 0.0;    // the stations' own: their wetted areas (discharge over speed) along
                            // the line between the two end stations, the trapezoid's rule
  f64 worst_section = 0.0;  // the largest |a section's discharge - its stations'|, m^3/s
};

/// **A mixed area to a domain** (W252, W306): `check_mixed_area`, then reach `which` of the list
/// `mixed_reaches` found in the area (an empty list is refused with a sentence, as is a `which` or
/// a reach the list and `waters.channels` do not hold), so that an area holding several reaches
/// makes each one's domain from the one list; the domain the area cut along that reach's axis at
/// its end stations, each moved to the nearest cell line; the bed the ground's at each cell's
/// centre (as
/// `domain_from_block` takes it); the rule beside baked water asked of every other water, the
/// reach's channel claimed; the edges (decision 4): upstream a flux edge of the first station's
/// discharge (a supercritical inflow, which takes its depth from outside too, is refused: no such
/// edge is built), downstream a critical edge where the reach ends on a steep baked one or a fall's
/// lip, a stage edge at the last station's level where it ends subcritical, the copying edge where
/// it ends supercritical, and the two sides along the reach outflow-only (a dry bank). The water at
/// tick 0 is the stations' answer: at each cell the level interpolated between the two stations it
/// lies abeam of, the cell wet where the channel is drawn there (`waters.drawn`, or its wet reach
/// without one) and the level stands over its bed; its momentum along the line's tangent, each
/// row's discharge shared by the wet cells' conveyance h^(5/3) / n and scaled so the row carries
/// the stations' discharge exactly. Manning's n is the area's, or the channel's where the area
/// gives 0. Which of an area's reaches a host wakes, and how two share it, is W253's.
bool mixed_domain(const scene::LiveWater& area, std::span<const MixedReach> reaches, u32 which,
                  const DomainWaters& waters, const DomainGround& ground, DomainDesc& out,
                  MixedStart* start, std::string* error);

}  // namespace engine::water_live
