#pragma once

// Which workgroups of a live grid a step must run (roadmap W403; docs/subsystems/water_live.md,
// "Only the wet workgroups"): the rule shaders/water_step.slang's mark_main applies on the card,
// said once more here so that cases without a device can hold it against the reference and cases
// with one can hold the card's list to it. The engine never marks on the CPU: the occupancy it
// would need lives on the card.

#include <core/base/types.h>

#include <cstring>
#include <span>

namespace engine::water_live {

/// A workgroup's occupancy in one copy of the state (the shader's k_wet_*): any bit set in any
/// plane of any of its cells, and a depth with any bit set in the column or row facing a neighbour.
inline constexpr u32 k_wet_any = 1u;
inline constexpr u32 k_wet_west = 2u;
inline constexpr u32 k_wet_east = 4u;
inline constexpr u32 k_wet_south = 8u;
inline constexpr u32 k_wet_north = 16u;
inline constexpr u32 k_wet_all = 31u;

/// StepParams::flags: state_in is the state's second copy, so its occupancy is the second.
inline constexpr u32 k_flag_second_copy = 512u;

/// The words a workgroup has in DeviceStep's buffer, each a run of a word a workgroup in the grid's
/// order: the first copy's occupancy, the second's, the inputs, and the list mark_main writes.
inline constexpr u32 k_wet_words_a_group = 4;

/// The most workgroups the form runs: an indirect dispatch's x, which every device allows this far
/// (Vulkan's least maxComputeWorkGroupCount). A larger grid steps every cell.
inline constexpr u32 k_most_wet_groups = 65535;

/// The workgroup's side, water_live.h's k_group_side (held equal there).
inline constexpr u32 k_wet_group_side = 16;

constexpr u32 wet_groups_along(u32 cells) noexcept {
  return cells / k_wet_group_side + (cells % k_wet_group_side != 0u ? 1u : 0u);
}

/// Whether a grid of nx by ny cells has few enough workgroups for the form.
constexpr bool wet_groups_fit(u32 nx, u32 ny) noexcept {
  return u64{wet_groups_along(nx)} * wet_groups_along(ny) <= u64{k_most_wet_groups};
}

/// Whether a step must run a workgroup (the shader's group_runs, operand for operand): `here` its
/// occupancy in the copy the step reads and `before` in the copy it writes over, `input` not zero
/// where a source or a fall gives it water, the four neighbours' occupancy in the copy read (0 past
/// the grid's side), and whether a ghost beside it holds water.
constexpr bool group_runs(u32 here, u32 before, u32 input, u32 west, u32 east, u32 south, u32 north,
                          bool ghost) noexcept {
  return ((here | before) & k_wet_any) != 0u || input != 0u || (west & k_wet_east) != 0u ||
         (east & k_wet_west) != 0u || (south & k_wet_north) != 0u || (north & k_wet_south) != 0u ||
         ghost;
}

/// mark_main over a grid `across` workgroups wide: `list` takes the due workgroups in the grid's
/// order and their count is returned. Every span has one value a workgroup; `inputs` and `ghosts`
/// may be empty (none).
inline u32 mark_groups(u32 across, std::span<const u32> here, std::span<const u32> before,
                       std::span<const u32> inputs, std::span<const u32> ghosts,
                       std::span<u32> list) noexcept {
  const u32 total = static_cast<u32>(here.size());
  u32 due = 0;
  for (u32 group = 0; group < total; ++group) {
    const u32 gx = group % across;
    const u32 west = gx > 0u ? here[group - 1u] : 0u;
    const u32 east = gx + 1u < across ? here[group + 1u] : 0u;
    const u32 south = group >= across ? here[group - across] : 0u;
    const u32 north = group + across < total ? here[group + across] : 0u;
    const u32 input = inputs.empty() ? 0u : inputs[group];
    const bool ghost = !ghosts.empty() && ghosts[group] != 0u;
    if (group_runs(here[group], before[group], input, west, east, south, north, ghost))
      list[due++] = group;
  }
  return due;
}

/// Whether a value has any bit set: a zero of either sign is told apart, as the card tells it.
template <class T>
bool any_bit(T value) noexcept {
  const T zero = T(0);
  return std::memcmp(&value, &zero, sizeof value) != 0;
}

/// Each workgroup's occupancy, ORed into `bits`, from planes of nx * ny values, the first the
/// depth: what store_occupancy leaves after a step has written them.
template <class T>
void add_occupancy(u32 nx, u32 ny, std::span<const T> planes, std::span<u32> bits) noexcept {
  const usize cells = usize{nx} * ny;
  const u32 across = wet_groups_along(nx);
  for (usize i = 0; i < planes.size(); ++i) {
    if (!any_bit(planes[i])) continue;
    const usize cell = i % cells;
    const u32 x = static_cast<u32>(cell % nx);
    const u32 y = static_cast<u32>(cell / nx);
    u32& group = bits[usize{y / k_wet_group_side} * across + x / k_wet_group_side];
    group |= k_wet_any;
    if (i >= cells) continue;  // only a depth reaches a neighbour
    const u32 lx = x % k_wet_group_side;
    const u32 ly = y % k_wet_group_side;
    if (lx == 0u) group |= k_wet_west;
    if (lx == k_wet_group_side - 1u) group |= k_wet_east;
    if (ly == 0u) group |= k_wet_south;
    if (ly == k_wet_group_side - 1u) group |= k_wet_north;
  }
}

}  // namespace engine::water_live
