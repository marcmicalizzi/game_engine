#pragma once

// **A network's water from its sources** (roadmap W120 stage A; channels.md, "Discharge"), and
// the planner as one writer of lines for the profile solver (profile.h).
//
// The discharge at a point of a link is the specific runoff over the point's contributing area
// plus the point sources upstream of it (`ChannelFlow`): a sum down the links, conserved at every
// confluence because the areas are, and carried through a lake of the plan into its outlet
// (W122), less what the lake loses. A link is **wet** from the first point at which that
// discharge, over a metre of its bed, is a sheet's (a critical depth of `wet_depth_m`, the falls'
// own threshold); a link that never reaches it is dry, and says why.
//
// `solve_network` then solves every wet link, downstream links first, so a tributary's last
// station meets the level its main stem was solved to, and writes each as a `WaterChannel`.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/channels/channels.h>
#include <domain/channels/profile.h>

#include <schemas/scene.h>
#include <string>

namespace engine::jobs {
class JobSystem;
}

namespace engine::channels {

// Why a link carries no water.
enum class DryReason : u8 {
  Wet = 0,
  // Its discharge never reaches a sheet's over its bed: an ephemeral gully.
  UnderSheet = 1,
  // Fewer than two of its points are kept (a tributary inside its main stem's banks) or wet.
  TooShort = 2,
};

// One link's water: the discharge at each point of its line, today, m^3/s; the first point that
// is wet (`line.size()` when none is); the link its water goes on into by the cell it ends at
// (~0u: a mouth, the region's edge, or a body between; a source's flow and a lake's loss go on
// through a lake of the plan all the same, `network_flow`); and what it came to.
struct LinkFlow {
  Vector<f64> discharge;
  u32 first_wet = 0;
  u32 down = ~0u;
  DryReason reason = DryReason::Wet;
  f64 tail_m3s = 0;      // the discharge at its last kept point
  f64 tail_sheet_m = 0;  // the critical depth of that discharge over the bed's width there
  f64 sources_m3s = 0;   // of `tail_m3s`, what point sources gave
};

struct NetworkFlow {
  Vector<LinkFlow> links;
  u32 wet = 0;
  u32 dry_under_sheet = 0;
  u32 dry_too_short = 0;
  u32 sources = 0;           // point sources that joined a link
  f64 wet_m = 0;             // metres of line that carry water
  f64 dry_m = 0;             // metres of kept line that do not
  f64 largest_m3s = 0;       // the largest discharge at any point
  f64 smallest_wet_m3s = 0;  // the smallest discharge a wet link ends with
  // W122: the plan's lakes that lose water (evaporation, seepage, a leak) and have an outlet, and
  // what was taken off their outlets and everything below them, m3/s, each lake's once.
  u32 lake_outlets = 0;
  f64 lake_loss_m3s = 0;
};

// `ChannelFlow`'s numbers in range. False with a sentence.
bool flow_in_range(const ChannelFlow& flow, std::string& error);

// **The discharge down a network.** False with a sentence for numbers out of range and for a
// source that stands further than `snap_m` from every channel point (named, with the distance).
bool network_flow(const ChannelLayer& layer, const ChannelNetwork& network, NetworkFlow& out,
                  std::string& error);

// **A course inside a larger stream's flood bed** (W450; channels.md, "A small stream inside a
// larger one's flood bed", which holds these words too). It is a stretch of one link's kept points
// (`ChannelLink::keep`: past them a tributary is inside its trunk's banks and the two have joined),
// one after another, each inside the flood bed of one other link that is larger there. Every one is
// counted, however short: a single point inside is a course, of no length.
//
//   * Inside: the point stands nearer to a stretch between two neighbouring points of the other
//     link's line than the bed reaches there on the point's side (`flood_left` and `flood_right`,
//     read between the two points as the cut reads them). A point on the edge is outside, and
//     there is no tolerance.
//   * Larger: the other link's discharge at the upper point of that stretch, `network_flow`'s, is
//     greater than the course's own at its point. An equal one is not larger.
//   * Its metres along the larger link: the steps the point's nearest place takes along that
//     link's line, summed with their signs and none counted longer than the course's own step, the
//     sum given without its sign. The bed's width there: its two reaches together, where they are
//     widest beside the course.
//   * Farther along than wide: those metres are more than that width. These courses are counted a
//     second time, apart from the rest.
//   * Crossing: the course comes into the bed on one side of the larger link's line and leaves it
//     on the other, read at its first and last point inside. One that comes in and leaves on the
//     same side is not a crossing, nor is one that begins or ends in the bed. These are counted
//     apart too.
//   * Where beds overlap: stretches of one link in different beds that share a point, or follow
//     one another with none between, are one course. Every bed of it is named, the one whose link
//     has the greatest discharge beside it first (of equals, the lower index), and each has its
//     own metres along, width and crossing. The course counts once in each of the three counts,
//     and its metres once: it goes farther along than wide if it does in any of its beds, and it
//     crosses if it crosses any of them.
//
// The count names what the plan did and changes none of it.
struct BedOfCourse {
  std::string inside;   // the larger link, named as the course's own is
  f64 along_m = 0;      // the course's metres along it
  f64 bed_width_m = 0;  // its bed there
  bool farther_along_than_wide = false;
  bool crosses = false;
};
struct CourseInBed {
  std::string link;          // the course's own, "<layer> link <index>"
  WorldPos from{}, to{};     // its first and last point inside
  f64 length_m = 0;          // of its own line between the two
  Vector<BedOfCourse> beds;  // every bed it lies in there, the greatest discharge's first
  bool farther_along_than_wide = false;  // in any of them
  bool crosses = false;                  // any of them
};
struct CoursesInBeds {
  u32 links = 0;                    // the links that hold a course
  u32 farther_along_than_wide = 0;  // of the courses, those that go farther along than wide
  u32 crossings = 0;                // of the courses, those that cross
  f64 course_m = 0;                 // the courses' lengths, summed
  u64 marks = 0;                    // what the count cost: the cells marked, not printed
  Vector<CourseInBed> courses;      // by link, then downstream
  void add(const CoursesInBeds& other);
};
// `flow` is this network's. Serial, and the same answer from every toolchain: it decides by sums,
// products, a division and a square root, and sorts by keys that are never equal. It marks the
// cells each flood bed's box touches, once a cell's length of line, and then tries every kept
// point once against the lines marked in its own cell: never every point against every bed. A cell
// is the lattice's, a metre or an eighth of the widest reach, whichever is the largest, so a cell's
// length of bed, or a shorter run of it, is at most 400 marks however wide the bed is, where no
// step of the line is longer than a cell (channels.md has the figures).
CoursesInBeds courses_in_beds(const ChannelLayer& layer, const ChannelNetwork& network,
                              const NetworkFlow& flow);
// The printed line's `in_beds` (apps.md), and the sentence a command says of one course.
JsonValue courses_in_beds_json(const CoursesInBeds& found);
std::string course_in_bed_text(const CourseInBed& course);

// One link solved: its profile and the block the description carries (`reach` and the flood
// bed's reaches at each station, and the bank's reach where the recipe moved it, as the planner's
// writer always wrote them). Empty for a dry link.
struct SolvedLink {
  bool wet = false;
  Profile profile;
  scene::WaterChannel block;
  // A wet link the profile refused (W129): the sentence, and the link is left dry. Empty for every
  // other link.
  std::string refused;
};
// What a link's block declares as its writer (`WaterChannel.derived_from`): the cook replaces
// the blocks that carry it and solves the ones that carry none, and reads no name to tell which.
inline std::string flow_writer(const ChannelLayer& layer) { return "channels " + layer.name; }
// **The planner's lines, solved** on `ground` — the composed ground the scene draws, cuts and
// all. Links are solved downstream first; `jobs` (nullable) solves the links of one generation a
// job each, and the result does not depend on it. `out` holds one entry a link, in link order.
bool solve_network(const ChannelLayer& layer, const ChannelNetwork& network,
                   const NetworkFlow& flow, const scene_gen::Ground& ground,
                   const ProfileOptions& options, jobs::JobSystem* jobs, Vector<SolvedLink>& out,
                   std::string& error);

}  // namespace engine::channels
