#pragma once

// **The open plane kept to where its water can get to** (roadmap W325; docs/subsystems/water.md,
// "Where its water can get to"; `water.open_reach`, off): the GPU's copy of the mask a scene's read
// floods (scene_gen/open_reach.h, which has the rule and the numbers), asked once by a pixel the
// open body's plane would cover, and by the ground its shore would wet. Read by open_reach.slang, by
// the pipelines of a scene that holds one and by no other.
//
// One buffer: this header, then a table entry a block of 64 by 64 nodes (`k_open_reach_clear`, or
// the block's index), then 128 words a block. Its address lies in two words of the open body's
// optics entry — the material table's entry after its material — that no water module reads: a mask
// names no struct of its own in the resolve's block and takes no bit of the material's flags.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>

#include <cmath>
#include <cstring>
#include <span>

namespace engine::gfx {

// The specialization constant open_reach.slang's `k_water_open_reach` is: 1 where a scene holds a
// mask, on the water modules' pipelines alone. Unset it is false and the driver folds the read
// away.
inline constexpr u32 k_spec_water_open_reach = 325u;

inline constexpr u32 k_open_reach_nodes = 64;   // a block's side (scene_gen::k_open_reach_block)
inline constexpr u32 k_open_reach_words = 128;  // and its bits
inline constexpr u32 k_open_reach_clear = 0xffffffffu;

// The header, mirrored by open_reach.slang's `OpenReachMask`.
struct OpenReachMask {
  Vec2 corner{};           // node (0, 0), (x, z), from the open body's instance, metres (ADR-0053)
  f32 inv_spacing = 0.0f;  // nodes per metre
  u32 blocks_x = 0;
  u32 blocks_z = 0;
  u32 pad0 = 0;
  u32 pad1 = 0;
  u32 pad2 = 0;
};

// The buffer's bytes.
inline void open_reach_bytes(const OpenReachMask& mask, std::span<const u32> table,
                             std::span<const u32> bits, Vector<u8>& out) {
  out.clear();
  out.resize(static_cast<u32>(sizeof(OpenReachMask) + table.size_bytes() + bits.size_bytes()));
  std::memcpy(out.data(), &mask, sizeof(mask));
  if (!table.empty())
    std::memcpy(out.data() + sizeof(mask), table.data(), table.size_bytes());
  if (!bits.empty())
    std::memcpy(out.data() + sizeof(mask) + table.size_bytes(), bits.data(), bits.size_bytes());
}

// The address in the open body's optics entry: its low word where another entry has its
// metallic-roughness texture and its high word where one has its normal map. A water module samples
// no texture of the entry, and an entry with no mask holds `k_no_texture` in both, which no buffer's
// address is.
inline void set_open_reach(ResolveMaterial& optics, u64 address) noexcept {
  optics.metallic_roughness_texture = static_cast<u32>(address);
  optics.normal_texture = static_cast<u32>(address >> 32u);
}

inline bool holds_open_reach(const ResolveMaterial& optics) noexcept {
  return (optics.metallic_roughness_texture & optics.normal_texture) != k_no_texture;
}

// open_reach.slang's `open_reach_dry`, step for step, over the buffer's bytes: `local` is the point
// (x, z) from the instance.
inline bool open_reach_dry(const Vector<u8>& bytes, Vec2 local) noexcept {
  OpenReachMask mask;
  std::memcpy(&mask, bytes.data(), sizeof(mask));
  const f32 x = std::floor((local.x - mask.corner.x) * mask.inv_spacing + 0.5f);
  const f32 z = std::floor((local.y - mask.corner.y) * mask.inv_spacing + 0.5f);
  if (!(x >= 0.0f && z >= 0.0f && x < static_cast<f32>(mask.blocks_x * k_open_reach_nodes) &&
        z < static_cast<f32>(mask.blocks_z * k_open_reach_nodes)))
    return false;
  const u32 nx = static_cast<u32>(x);
  const u32 nz = static_cast<u32>(z);
  const auto word = [&](u32 k) {
    u32 v = 0;
    std::memcpy(&v, bytes.data() + sizeof(OpenReachMask) + usize{k} * sizeof(u32), sizeof(v));
    return v;
  };
  const u32 block =
      word((nz / k_open_reach_nodes) * mask.blocks_x + nx / k_open_reach_nodes);
  if (block == k_open_reach_clear) return false;
  const u32 at = (nz % k_open_reach_nodes) * k_open_reach_nodes + nx % k_open_reach_nodes;
  const u32 bits =
      word(mask.blocks_x * mask.blocks_z + block * k_open_reach_words + at / 32u);
  return ((bits >> (at % 32u)) & 1u) != 0u;
}

}  // namespace engine::gfx
