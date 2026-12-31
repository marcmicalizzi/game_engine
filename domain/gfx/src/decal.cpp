// The decals' block (decal.h; docs/subsystems/renderer.md, "Projected decals"; roadmap R467).

#include <domain/gfx/decal.h>

#include <cstring>

namespace engine::gfx {

void place_decal(const DecalPlace& place, DecalBox& box) noexcept {
  const Vec3 axes[3] = {rotate(place.turn, Vec3{1.0f, 0.0f, 0.0f}),
                        rotate(place.turn, Vec3{0.0f, 1.0f, 0.0f}),
                        rotate(place.turn, Vec3{0.0f, 0.0f, 1.0f})};
  const f32 sizes[3] = {place.size.x, place.size.y, place.size.z};
  const f32 centre[3] = {place.centre.x, place.centre.y, place.centre.z};
  for (u32 i = 0; i < 3; ++i) {
    const f32 inverse = 1.0f / sizes[i];
    box.rows[i] = Vec4{axes[i].x * inverse, axes[i].y * inverse, axes[i].z * inverse, centre[i]};
  }
}

ResolveLight decal_reach(const DecalPlace& place) noexcept {
  ResolveLight sphere;
  sphere.position_radius =
      Vec4{place.centre.x, place.centre.y, place.centre.z, 0.5f * length(place.size)};
  sphere.direction_type = Vec4{0.0f, 0.0f, 0.0f, k_light_point};
  return sphere;
}

u64 decal_block_room(u32 count) noexcept {
  if (count == 0) return 0;
  return sizeof(DecalHeader) + u64{count} * sizeof(DecalBox) + sizeof(LightGrid) +
         u64{k_decal_grid_words} * sizeof(u32);
}

u64 write_decal_block(std::span<const DecalBox> boxes, std::span<const ResolveLight> reach,
                      std::span<u32> cells, u8* out) noexcept {
  if (boxes.empty() || boxes.size() > k_max_decals) return 0;
  const u64 behind_boxes = sizeof(DecalHeader) + boxes.size() * sizeof(DecalBox);
  DecalHeader header;
  header.count = static_cast<u32>(boxes.size());
  LightGrid grid;
  // The room is the caller's working words or the block's, whichever is less.
  const usize words = cells.size() < k_decal_grid_words ? cells.size() : usize{k_decal_grid_words};
  const bool listed = reach.size() == boxes.size() && words != 0 &&
                      build_light_grid(reach, cells.subspan(0, words), grid);
  if (listed) header.grid = static_cast<u32>(behind_boxes);
  std::memcpy(out, &header, sizeof(header));
  std::memcpy(out + sizeof(header), boxes.data(), boxes.size() * sizeof(DecalBox));
  if (!listed) return behind_boxes;
  const u64 cell_bytes = light_grid_bytes(grid) - sizeof(grid);
  std::memcpy(out + behind_boxes, &grid, sizeof(grid));
  std::memcpy(out + behind_boxes + sizeof(grid), cells.data(), cell_bytes);
  return behind_boxes + sizeof(grid) + cell_bytes;
}

}  // namespace engine::gfx
