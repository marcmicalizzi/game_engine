#include <core/base/assert.h>
#include <systems/renderer/view_set.h>
#include <systems/volumetrics/sun_volume.h>

#include <algorithm>
#include <cmath>

namespace engine::volumetrics {

static_assert(k_sun_volume_max_views == renderer::k_max_views,
              "SunVolumeParams::view and shaders/sun_volume.slang hold a set's views");

SunVolumeDesc sun_volume_desc(f32 cell_m, u32 side, u32 levels, u32 refresh) noexcept {
  SunVolumeDesc out;
  // Down to a power of two, so that a level's cell divides the world's 64 m cell a whole number of
  // times and the lattice's index is whole-number arithmetic.
  out.cell_m = 0.125f;
  while (out.cell_m < 1.0f && out.cell_m * 2.0f <= cell_m)
    out.cell_m *= 2.0f;
  out.side = side > 64u ? 128u : 64u;
  out.levels = std::clamp(levels, 1u, k_sun_volume_max_levels);
  out.refresh = 1;
  while (out.refresh < 8u && out.refresh * 2u <= refresh)
    out.refresh *= 2u;
  return out;
}

u32 sun_volume_level_words(const SunVolumeDesc& desc) noexcept {
  return desc.side * desc.side * (desc.side / 2u) / 32u;
}

u64 sun_volume_bytes(const SunVolumeDesc& desc) noexcept {
  return u64{sun_volume_level_words(desc)} * desc.levels * 8u;
}

u32 sun_volume_axis(Vec3 sun) noexcept {
  u32 a = 0;
  for (u32 i = 1; i < 3; ++i)
    if (std::fabs(sun[i]) > std::fabs(sun[a])) a = i;
  return a;
}

Vec3 sun_volume_to_uva(u32 axis, Vec3 x) noexcept {
  return Vec3{x[(axis + 1u) % 3u], x[(axis + 2u) % 3u], x[axis]};
}

Vec3 sun_volume_from_uva(u32 axis, Vec3 x) noexcept {
  Vec3 out{};
  out[(axis + 1u) % 3u] = x.x;
  out[(axis + 2u) % 3u] = x.y;
  out[axis] = x.z;
  return out;
}

void sun_volume_layout(const SunVolumeDesc& desc, Vec3 sun, const WorldEye& eye,
                       SunVolumeState& state, SunVolumeParams& out) noexcept {
  const u32 axis = sun_volume_axis(sun);
  const Vec3 along = sun_volume_to_uva(axis, sun);
  const Vec3 turned = sun - state.sun;
  const bool kept = state.valid && state.axis == axis &&
                    dot(turned, turned) <= k_sun_volume_jump * k_sun_volume_jump;
  out.sun = Vec4{sun, out.sun.w};
  out.lean_u = along.x / along.z;
  out.lean_v = along.y / along.z;
  out.sunward = along.z >= 0.0f ? 1.0f : -1.0f;
  out.axis = axis;
  out.side = desc.side;
  out.levels = desc.levels;
  out.refresh = desc.refresh;
  state.frame += 1;
  out.turn = static_cast<u32>(state.frame % desc.refresh);
  out.frame = state.frame;
  out.reach = static_cast<f32>(desc.side / 2u - k_sun_volume_margin);
  out.level_words = sun_volume_level_words(desc);
  const i32 eye_cell[3] = {eye.cell.x, eye.cell.y, eye.cell.z};
  for (u32 l = 0; l < desc.levels; ++l) {
    SunVolumeLevel& level = out.level[l];
    level.cell = desc.cell_m * static_cast<f32>(1u << l);
    level.slice = 2.0f * level.cell;
    level.kept = kept ? 1u : 0u;
    for (u32 i = 0; i < 3; ++i) {
      const u32 world_axis = (axis + 1u + i) % 3u;  // u, v, then a itself
      const f32 step = i == 2 ? level.slice : level.cell;
      const i32 count = static_cast<i32>(i == 2 ? desc.side / 2u : desc.side);
      const f32 local = eye.local[world_axis];
      // Whole steps from the corner of the eye's own 64 m cell: at most a few hundred, so the
      // product is exact and the corner keeps the eye's own precision anywhere in the world.
      const i32 from_cell = static_cast<i32>(std::floor(local / step)) - count / 2;
      level.corner[i] =
          (static_cast<f32>(from_cell) * step - local) - eye.residual[world_axis];
      const i64 steps_a_cell = static_cast<i64>(k_world_cell_m_f32 / step);
      const i64 lo = i64{eye_cell[world_axis]} * steps_a_cell + from_cell;
      level.lo[i] = static_cast<i32>(static_cast<u32>(static_cast<u64>(lo) & 0xffffffffu));
      level.shift[i] = static_cast<i32>(
          std::clamp(lo - state.lo[l][i], -static_cast<i64>(count), static_cast<i64>(count)));
      state.lo[l][i] = lo;
    }
  }
  state.valid = true;
  state.axis = axis;
  state.sun = sun;
}

void sun_volume_view(const renderer::FramePassView& view, u32 froxels_x, u32 froxels_y,
                     SunVolumeView& out) noexcept {
  out = SunVolumeView{};
  if (view.panini) return;  // width 0: its region is not its picture, and the medium skips it
  const Mat4& m = view.view_proj;
  out.row_x = Vec4{m.at(0, 0), m.at(0, 1), m.at(0, 2), m.at(0, 3)};
  out.row_y = Vec4{m.at(1, 0), m.at(1, 1), m.at(1, 2), m.at(1, 3)};
  out.row_w = Vec4{m.at(3, 0), m.at(3, 1), m.at(3, 2), m.at(3, 3)};
  out.clip_to_eye = view.clip_to_eye;
  out.visibility = view.visibility;
  out.width = view.source_width;
  out.height = view.source_height;
  out.tile_w = std::max(1u, (view.source_width + k_sun_tiles_x - 1u) / k_sun_tiles_x);
  out.tile_h = std::max(1u, (view.source_height + k_sun_tiles_y - 1u) / k_sun_tiles_y);
  out.column_x = 2.0f / static_cast<f32>(std::max(froxels_x, 1u));
  out.column_y = 2.0f / static_cast<f32>(std::max(froxels_y, 1u));
}

// ---- the shader's functions (shaders/sun_volume.slang, name for name) ---------------------------

namespace {

Vec3 centre_uva(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept {
  const SunVolumeLevel& g = p.level[level];
  return Vec3{g.corner[0] + (static_cast<f32>(c[0]) + 0.5f) * g.cell,
              g.corner[1] + (static_cast<f32>(c[1]) + 0.5f) * g.cell,
              g.corner[2] + (static_cast<f32>(c[2]) + 0.5f) * g.slice};
}

// The low bits of a window's cell's index in the world's lattice.
u32 world_index(const SunVolumeParams& p, u32 level, const u32 c[3], u32 i) noexcept {
  return static_cast<u32>(p.level[level].lo[i]) + c[i];
}

// The most `row . (x, 1)` is over a box.
f32 most(const Vec4& row, Vec3 middle, Vec3 half) noexcept {
  return row.x * middle.x + row.y * middle.y + row.z * middle.z + row.w +
         std::fabs(row.x) * half.x + std::fabs(row.y) * half.y + std::fabs(row.z) * half.z;
}

bool view_needs(const SunVolumeParams& p, const SunVolumeView& v, const f32* tiles, Vec3 middle,
                Vec3 half) noexcept {
  if (v.width == 0) return false;
  const Vec4 w = v.row_w;
  if (most(w, middle, half) < 0.0f || most(w + v.row_x, middle, half) < 0.0f ||
      most(w - v.row_x, middle, half) < 0.0f || most(w + v.row_y, middle, half) < 0.0f ||
      most(w - v.row_y, middle, half) < 0.0f) {
    return false;
  }
  if (tiles == nullptr) return true;
  f32 lo_x = 1.0e30f, hi_x = -1.0e30f, lo_y = 1.0e30f, hi_y = -1.0e30f;
  for (u32 k = 0; k < 8; ++k) {
    const Vec4 q{middle.x + ((k & 1u) != 0 ? half.x : -half.x),
                 middle.y + ((k & 2u) != 0 ? half.y : -half.y),
                 middle.z + ((k & 4u) != 0 ? half.z : -half.z), 1.0f};
    const f32 qw = dot(w, q);
    if (qw <= 1.0e-4f) return true;  // it reaches behind the eye: its place has no edges
    const f32 x = dot(v.row_x, q) / qw;
    const f32 y = dot(v.row_y, q) / qw;
    lo_x = std::min(lo_x, x);
    hi_x = std::max(hi_x, x);
    lo_y = std::min(lo_y, y);
    hi_y = std::max(hi_y, y);
  }
  const f32 width = static_cast<f32>(v.width);
  const f32 height = static_cast<f32>(v.height);
  const f32 tile_w = static_cast<f32>(v.tile_w);
  const f32 tile_h = static_cast<f32>(v.tile_h);
  const auto tile = [](f32 at, f32 pixels, f32 size, u32 count) {
    const f32 t = std::floor(std::clamp(at, 0.0f, 1.0f) * pixels / size);
    return std::min(static_cast<u32>(t), count - 1u);
  };
  const u32 x0 = tile((lo_x - v.column_x) * 0.5f + 0.5f, width, tile_w, k_sun_tiles_x);
  const u32 x1 = tile((hi_x + v.column_x) * 0.5f + 0.5f, width, tile_w, k_sun_tiles_x);
  const u32 y0 = tile(0.5f - (hi_y + v.column_y) * 0.5f, height, tile_h, k_sun_tiles_y);
  const u32 y1 = tile(0.5f - (lo_y - v.column_y) * 0.5f, height, tile_h, k_sun_tiles_y);
  if ((x1 - x0 + 1u) * (y1 - y0 + 1u) > 16u) return true;  // a large box near the eye
  f32 far_m = p.near_m;
  for (u32 y = y0; y <= y1; ++y)
    for (u32 x = x0; x <= x1; ++x)
      far_m = std::max(far_m, tiles[y * k_sun_tiles_x + x]);
  const Vec3 gap{std::max(std::fabs(middle.x) - half.x, 0.0f),
                 std::max(std::fabs(middle.y) - half.y, 0.0f),
                 std::max(std::fabs(middle.z) - half.z, 0.0f)};
  return length(gap) <= far_m * p.sun.w;
}

// One level's answer at `x` (u, v, a): the share of the spline's weight that is blocked, of the
// weight that has an answer.
f32 level_lit(const SunVolumeParams& p, const u32* cells, u32 level, Vec3 x,
              u32* missing) noexcept {
  const SunVolumeLevel& g = p.level[level];
  const i32 side = static_cast<i32>(p.side);
  // One slice sunward of the point: both slices it lies between are then on the sun's side of it.
  const f32 q = (x.z - g.corner[2]) / g.slice - 0.5f + p.sunward;
  const f32 q0 = std::floor(q);
  f32 blocked = 0.0f;
  f32 known = 0.0f;
  for (i32 k = 0; k < 2; ++k) {
    const i32 slice = static_cast<i32>(q0) + k;
    const f32 slice_weight = k == 0 ? 1.0f - (q - q0) : q - q0;
    if (slice < 0 || slice >= side / 2) {
      if (missing != nullptr && slice_weight > 0.0f) *missing += 16u;
      continue;
    }
    const f32 along = g.corner[2] + (static_cast<f32>(slice) + 0.5f) * g.slice - x.z;
    const f32 at_u = (x.x + p.lean_u * along - g.corner[0]) / g.cell - 0.5f;
    const f32 at_v = (x.y + p.lean_v * along - g.corner[1]) / g.cell - 0.5f;
    const f32 u0 = std::floor(at_u);
    const f32 v0 = std::floor(at_v);
    f32 wu[4];
    f32 wv[4];
    sun_volume_spline(at_u - u0, wu);
    sun_volume_spline(at_v - v0, wv);
    for (i32 j = 0; j < 4; ++j) {
      for (i32 i = 0; i < 4; ++i) {
        const i32 cu = static_cast<i32>(u0) - 1 + i;
        const i32 cv = static_cast<i32>(v0) - 1 + j;
        const f32 weight = slice_weight * wv[j] * wu[i];
        bool answered = false;
        if (cu >= 0 && cv >= 0 && cu < side && cv < side) {
          const u32 c[3] = {static_cast<u32>(cu), static_cast<u32>(cv), static_cast<u32>(slice)};
          u32 bit = 0;
          const u32 word = sun_volume_word(p, level, c, bit);
          answered = ((cells[word * 2u + 1u] >> bit) & 1u) != 0;
          if (answered) {
            known += weight;
            if (((cells[word * 2u] >> bit) & 1u) != 0) blocked += weight;
          }
        }
        if (!answered && missing != nullptr && weight > 0.0f) *missing += 1u;
      }
    }
  }
  return known > 0.0f ? 1.0f - blocked / known : 1.0f;
}

}  // namespace

Vec3 sun_volume_centre(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept {
  return sun_volume_from_uva(p.axis, centre_uva(p, level, c));
}

void sun_volume_cell_index(const SunVolumeParams& p, u32 level, const u32 c[3],
                           u32 out[3]) noexcept {
  const SunVolumeLevel& g = p.level[level];
  for (u32 i = 0; i < 3; ++i) {
    // Rounded, as the shader's is, whose division may fall just under the whole number.
    const u32 steps = static_cast<u32>(k_world_cell_m_f32 / (i == 2 ? g.slice : g.cell) + 0.5f);
    out[i] = world_index(p, level, c, i) & (steps - 1u);
  }
}

u32 sun_volume_word(const SunVolumeParams& p, u32 level, const u32 c[3], u32& bit) noexcept {
  const u32 u = world_index(p, level, c, 0) & (p.side - 1u);
  const u32 v = world_index(p, level, c, 1) & (p.side - 1u);
  const u32 a = world_index(p, level, c, 2) & (p.side / 2u - 1u);
  bit = u & 31u;
  return level * p.level_words + (a * p.side + v) * (p.side / 32u) + (u >> 5);
}

bool sun_volume_turn(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept {
  const u32 u = world_index(p, level, c, 0);
  const u32 v = world_index(p, level, c, 1);
  const u32 a = world_index(p, level, c, 2);
  // The eight cells of every two by two by two block have the eight orders.
  const u32 order = ((u ^ v ^ a) & 1u) | ((v ^ a) & 1u) << 1 | (a & 1u) << 2;
  return ((order + p.turn) & (p.refresh - 1u)) == 0u;
}

bool sun_volume_kept(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept {
  const SunVolumeLevel& g = p.level[level];
  if (g.kept == 0) return false;
  for (u32 i = 0; i < 3; ++i) {
    const i32 count = static_cast<i32>(i == 2 ? p.side / 2u : p.side);
    const i32 was = static_cast<i32>(c[i]) + g.shift[i];
    if (was < 0 || was >= count) return false;
  }
  return true;
}

bool sun_volume_needed(const SunVolumeParams& p, const f32* tiles, u32 level,
                       const u32 c[3]) noexcept {
  const SunVolumeLevel& g = p.level[level];
  const Vec3 at = centre_uva(p, level, c);
  // The points that read the cell lie up to two slices behind it along the sun's line, and within
  // the spline's two cells of that line.
  const f32 back = -2.0f * g.slice * p.sunward;  // along `a`, from the cell to its farthest reader
  const f32 reach_u = p.lean_u * back;
  const f32 reach_v = p.lean_v * back;
  const f32 pad = 2.0f * g.cell;
  const Vec3 lo{at.x + std::min(reach_u, 0.0f) - pad, at.y + std::min(reach_v, 0.0f) - pad,
                at.z + std::min(back, 0.0f)};
  const Vec3 hi{at.x + std::max(reach_u, 0.0f) + pad, at.y + std::max(reach_v, 0.0f) + pad,
                at.z + std::max(back, 0.0f)};
  // The level answers only between the last one's hand-over and its own reach.
  const f32 least = std::max({lo.x, -hi.x, lo.y, -hi.y, lo.z, -hi.z, 0.0f});
  if (least > p.reach * g.cell) return false;
  if (level > 0) {
    const f32 farthest = std::max({-lo.x, hi.x, -lo.y, hi.y, -lo.z, hi.z});
    if (farthest < 0.5f * (p.reach - static_cast<f32>(k_sun_volume_band)) * g.cell) return false;
  }
  const Vec3 middle = sun_volume_from_uva(p.axis, (lo + hi) * 0.5f);
  const Vec3 half = sun_volume_from_uva(p.axis, (hi - lo) * 0.5f);
  for (u32 v = 0; v < p.view_count; ++v) {
    const f32* own = tiles == nullptr ? nullptr : tiles + usize{v} * k_sun_tiles;
    if (view_needs(p, p.view[v], own, middle, half)) return true;
  }
  return false;
}

void sun_volume_spline(f32 t, f32 out[4]) noexcept {
  const f32 s = 1.0f - t;
  const f32 t2 = t * t;
  const f32 s2 = s * s;
  out[0] = s2 * s / 6.0f;
  out[1] = (4.0f - 6.0f * t2 + 3.0f * t2 * t) / 6.0f;
  out[2] = (4.0f - 6.0f * s2 + 3.0f * s2 * s) / 6.0f;
  out[3] = t2 * t / 6.0f;
}

bool sun_volume_pick(const SunVolumeParams& p, f32 r, u32& level, f32& next) noexcept {
  for (u32 l = 0; l < p.levels; ++l) {
    const f32 cells = r / p.level[l].cell;
    if (cells >= p.reach) continue;
    level = l;
    const f32 band = static_cast<f32>(k_sun_volume_band);
    next = std::clamp((cells - (p.reach - band)) / band, 0.0f, 1.0f);
    return true;
  }
  return false;
}

f32 sun_volume_lit(const SunVolumeParams& p, const u32* cells, Vec3 x, u32* missing) noexcept {
  const f32 r = std::max({std::fabs(x.x), std::fabs(x.y), std::fabs(x.z)});
  u32 level = 0;
  f32 next = 0.0f;
  if (!sun_volume_pick(p, r, level, next)) return 1.0f;
  const Vec3 at = sun_volume_to_uva(p.axis, x);
  const f32 own = level_lit(p, cells, level, at, missing);
  if (next <= 0.0f) return own;
  const f32 other = level + 1u < p.levels ? level_lit(p, cells, level + 1u, at, missing) : 1.0f;
  return own + (other - own) * next;
}

}  // namespace engine::volumetrics
