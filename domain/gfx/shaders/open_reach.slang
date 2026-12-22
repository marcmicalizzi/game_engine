// **The open plane kept to where its water can get to, read** (roadmap W325;
// docs/subsystems/water.md, "Where its water can get to"; gfx/open_reach.h, the buffer and its CPU
// mirror). One bit for the point of the plane a pixel meets, or of the ground a pixel holds: set,
// and the ground there is below the level and no water reaches it. No entry point:
// visibility_resolve.slang includes it, in the water modules alone, for `open_water_pixel` and for
// the wet ground (`water_ground_wetness_of`).

#ifndef OPEN_REACH_SLANG
#define OPEN_REACH_SLANG 1

// gfx::k_spec_water_open_reach, set where the scene holds a mask (`water.open_reach` on at its load,
// and some ground its water cannot get to). False, its default, the driver folds the read and its
// branch away.
[vk::constant_id(325)] const bool k_water_open_reach = false;

// Mirrors gfx::OpenReachMask (32 bytes): the table right after it, the blocks' bits after that.
struct OpenReachMask {
  float2 corner;
  float inv_spacing;
  uint blocks_x;
  uint blocks_z;
  uint pad0;
  uint pad1;
  uint pad2;
};
static const uint64_t k_open_reach_header_bytes = 32;  // sizeof(gfx::OpenReachMask)

// Whether the plane's point `local`, (x, z) from the open body's instance, is one its water cannot
// get to. `flags`, `low` and `high` are the optics entry's: the two words are the buffer's address
// only where the flags say so (gfx::set_open_reach), and are texture slots on every other entry of
// the table. Called where `k_water_open_reach` is true and nowhere else. gfx::open_reach_dry, step
// for step.
bool open_reach_dry(uint flags, uint low, uint high, float2 local) {
  if ((flags & k_material_water_reach) == 0) return false;
  const uint64_t at = (uint64_t(high) << 32) | uint64_t(low);
  const OpenReachMask mask = ((OpenReachMask*)at)[0];
  const float2 n = floor((local - mask.corner) * mask.inv_spacing + 0.5);
  if (!(n.x >= 0.0 && n.y >= 0.0 && n.x < float(mask.blocks_x * 64u) &&
        n.y < float(mask.blocks_z * 64u)))
    return false;
  const uint2 node = uint2(n);
  uint* words = (uint*)(at + k_open_reach_header_bytes);
  const uint block = words[(node.y / 64u) * mask.blocks_x + node.x / 64u];
  if (block == 0xffffffffu) return false;
  const uint bit = (node.y % 64u) * 64u + node.x % 64u;
  const uint bits = words[mask.blocks_x * mask.blocks_z + block * 128u + bit / 32u];
  return ((bits >> (bit % 32u)) & 1u) != 0u;
}

#endif
