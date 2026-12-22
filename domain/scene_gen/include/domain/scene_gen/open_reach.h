#pragma once

// **Where an open body's water can get to** (roadmap W325; docs/subsystems/scene_gen.md, "Water
// that is joined"; docs/experiments/open-water-reach.md): an open body is drawn as a plane at its
// level with no edge, so ground below the level that no water reaches — a cellar, a cutting, a
// closed basin inland — would hold the sea. This is the flood that finds those places when a scene
// is read, and the mask that remembers them: one bit a node, kept for **dry** nodes only.
//
// **The rule.** Nodes stand every `spacing_mm` over a square domain. A node whose ground is below
// the level is joined to its four neighbours that are; a joined group is reached when one of its
// nodes stands inside the body's own outline or on the domain's border (what lies past it is not
// known, so it stays the sea). Every other node below the level is dry.
//
// **Where it cannot be told, nothing is dried**: an outline that holds no node below the level says
// nothing of where the sea is, and two open bodies would share the one mask at two levels. Either
// is left as it is drawn with no mask, and `OpenReachReport::left` says why.
//
// **The rim.** A point is answered by its nearest node, so a basin with upright walls would show
// half a node of water along them, where the nearest node stands on the wall's top. A node on land
// that has a dry node among its eight neighbours and no reached one is therefore dry too. Where a
// wall one node thick stands between a basin and the sea the wall's node stays unmarked: the sea's
// side is right and the basin's side shows up to half a node of water against that wall.
//
// **Outside the mask is not dry**: a scene with no such ground holds an empty mask, and every
// reader's answer is then the one it gave before there was a mask.
//
// **Determinism.** Integer millimetres and a comparison of one height with the level, then connected
// components over integer indices joined to the smaller, so the mask is the same bytes at any job
// count and on every toolchain wherever the ground's own heights are.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <schemas/scene.h>
#include <span>

namespace engine::jobs {
class JobSystem;
}

namespace engine::scene_gen {

struct Ground;

// **The lattice's spacing, and with it how narrow a passage may be missed**: two nodes, so 2 m. A
// channel, a ditch or a doorway narrower than this between the sea and a hollow may be read as
// shut. The one number to change; the cost goes with its inverse square.
inline constexpr i64 k_open_reach_spacing_mm = 1000;

// The most nodes a side: 4 km at 1 m. A larger domain is asked at a wider spacing, grown by a
// quarter at a time, and the load says which.
inline constexpr u32 k_open_reach_max_side = 4001;

// Nodes a side of a mask's block, and its bits as words.
inline constexpr u32 k_open_reach_block = 64;
inline constexpr u32 k_open_reach_block_words = k_open_reach_block * k_open_reach_block / 32;
inline constexpr u32 k_open_reach_no_block = 0xffffffffu;

// `water.open_reach`: whether a scene's open body is held to where its water can get to. Read once
// a load, by the renderer's scene read and by engine-content's; off: no flood and no mask.
bool open_reach_enabled() noexcept;

// The mask: read-only once built, and asked by any number of threads.
class OpenReach {
 public:
  bool empty() const noexcept { return table_.empty(); }
  // Whether the open body's water is kept from this point, whole millimetres of the world. The
  // nearest node's bit; false outside the mask.
  bool dry_mm(i64 x_mm, i64 z_mm) const noexcept;
  // The same of a point in metres, by its nearest millimetre.
  bool dry(f64 x, f64 z) const noexcept;

  // What the GPU's copy is made from (gfx/open_reach.h): the first node's place, and the blocks as
  // `blocks_x * blocks_z` table entries (`k_open_reach_no_block`, or a block's index) and
  // `k_open_reach_block_words` words a block, bit `x & 31` of word `(z * 64 + x) / 32`.
  i64 corner_x_mm() const noexcept { return corner_x_mm_; }
  i64 corner_z_mm() const noexcept { return corner_z_mm_; }
  i64 spacing_mm() const noexcept { return spacing_mm_; }
  u32 blocks_x() const noexcept { return blocks_x_; }
  u32 blocks_z() const noexcept { return blocks_z_; }
  std::span<const u32> table() const noexcept { return {table_.data(), table_.size()}; }
  std::span<const u32> bits() const noexcept { return {bits_.data(), bits_.size()}; }
  u64 bytes() const noexcept { return (u64{table_.size()} + bits_.size()) * sizeof(u32); }

 private:
  friend class OpenReachBuilder;
  i64 corner_x_mm_ = 0;
  i64 corner_z_mm_ = 0;
  i64 spacing_mm_ = k_open_reach_spacing_mm;
  u32 blocks_x_ = 0;
  u32 blocks_z_ = 0;
  Vector<u32> table_;
  Vector<u32> bits_;
};

// The square of the world the flood asks, whole millimetres, both ends included.
struct OpenReachDomain {
  i64 x0_mm = 0, z0_mm = 0;
  i64 x1_mm = 0, z1_mm = 0;
};
// A terrain's own square: `extent_m` either side of the origin.
OpenReachDomain open_reach_domain(f64 extent_m) noexcept;

struct OpenReachOptions {
  i64 spacing_mm = k_open_reach_spacing_mm;
  u32 max_side = k_open_reach_max_side;
};

// One joined group of dry ground.
struct OpenReachBasin {
  f64 x = 0.0, z = 0.0;  // the mean of its nodes, metres
  f64 area_m2 = 0.0;     // its nodes, each a square of the spacing
};
inline constexpr u32 k_open_reach_basins_named = 16;

// Why an open body was left without a mask (`OpenReachReport::left`), for the load's log.
inline constexpr const char* k_open_reach_no_water =
    "no ground inside its outline is below its level, so there is nowhere to flood from";
inline constexpr const char* k_open_reach_two_bodies =
    "the scene has more than one open body, and one mask cannot hold two levels";

// What a flood did, for the load's summary and its log.
struct OpenReachReport {
  i64 spacing_asked_mm = 0;
  i64 spacing_mm = 0;  // wider than asked where the domain passed `max_side`
  u32 nodes_x = 0, nodes_z = 0;
  u64 heights = 0;    // heights read from the ground
  u64 runs = 0;       // runs of ground below the level along the rows: what the transient goes with
  u64 dry_nodes = 0;  // nodes of the basins
  u64 rim_nodes = 0;  // nodes on land marked with them
  u32 basins = 0;
  Vector<OpenReachBasin> largest;  // by area, at most `k_open_reach_basins_named`
  // One of the two sentences above, where the body is one a mask is for and its reach could not be
  // found; null otherwise.
  const char* left = nullptr;
};

// Floods `ground` for `body` and writes the mask. False, with an empty mask, for a body this is not
// asked of: a closed one, an open one drawn as a fill, which keeps its own flooded region, or one
// whose outline the water's reader refuses (it says why); and for one with no ground below its
// level inside its outline (`left`). True with an empty mask: nothing the level is over is out of
// the water's reach.
// `jobs`: the performance pool the heights are read on, or null for this thread.
bool build_open_reach(const scene::WaterBody& body, const Ground& ground,
                      const OpenReachDomain& domain, const OpenReachOptions& options,
                      jobs::JobSystem* jobs, OpenReach& out, OpenReachReport* report = nullptr);

}  // namespace engine::scene_gen
