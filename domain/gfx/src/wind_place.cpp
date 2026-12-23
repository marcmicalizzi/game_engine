// The wind at a place: the sampler and the builders' registry (wind_place.h;
// docs/subsystems/gfx.md, "The wind at a place").
#include <domain/gfx/wind_place.h>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace engine::gfx {

namespace {

// Where sector s blows to: s * 22.5 degrees, the nearest doubles (wind_field::sector_to's table).
void sector_unit(u32 s, f64& x, f64& z) noexcept {
  constexpr f64 k_quarter[5] = {1.0, 0.92387953251128674, 0.70710678118654757, 0.38268343236508978,
                                0.0};
  const u32 q = (s % k_wind_place_sectors) / 4, r = s % 4;
  const f64 c = k_quarter[r], n = k_quarter[4 - r];
  switch (q) {
    case 0: x = c, z = n; break;
    case 1: x = -n, z = c; break;
    case 2: x = -c, z = -n; break;
    default: x = n, z = -c; break;
  }
}

struct Decoded {
  f64 along = 1.0, across = 0.0, up = 0.0, turbulence = 1.0;
};

Decoded decode(const WindCell& c) noexcept {
  return Decoded{static_cast<f64>(c.along) / k_wind_place_steps,
                 static_cast<f64>(c.across) / k_wind_place_steps,
                 static_cast<f64>(c.up) / k_wind_place_steps,
                 static_cast<f64>(c.turbulence) / k_wind_place_turb_steps};
}

const WindFieldTile* tile_at(const WindFieldView& view, f64 x, f64 z, f64& fx, f64& fz) noexcept {
  for (const WindFieldTile& t : view.tiles) {
    if (t.nx == 0 || t.nz == 0 || !(t.cell_m > 0.0f)) continue;
    const f64 lx = x - static_cast<f64>(t.corner_x_mm) * 0.001;
    const f64 lz = z - static_cast<f64>(t.corner_z_mm) * 0.001;
    const f64 cell = static_cast<f64>(t.cell_m);
    if (lx < 0.0 || lz < 0.0 || lx >= cell * t.nx || lz >= cell * t.nz) continue;
    fx = lx / cell - 0.5;
    fz = lz / cell - 0.5;
    return &t;
  }
  return nullptr;
}

// The four cell centres round a place and their weights: each corner's tile and its cell there.
struct Corners {
  const WindFieldTile* tile[4] = {};
  u32 at[4] = {};
  f64 w[4] = {};
};

// Cell (i, k) of the lattice tile `t` stands on, possibly outside `t`: the tile of the view holding
// it, on the same lattice (its corner whole cells from `t`'s, the same cell and slices), or null.
// Whole millimetres throughout, so a neighbour's cell is found exactly (W271: a field over many
// tiles is one lattice from the world's origin).
const WindFieldTile* lattice_tile(const WindFieldView& view, const WindFieldTile& t, i64 i, i64 k,
                                  u32& at) noexcept {
  const i64 cell_mm = static_cast<i64>(std::llround(static_cast<f64>(t.cell_m) * 1000.0));
  if (cell_mm <= 0) return nullptr;
  for (const WindFieldTile& u : view.tiles) {
    if (&u == &t || u.cell_m != t.cell_m || u.layers_m.size() != t.layers_m.size() || u.nx == 0 ||
        u.nz == 0 || u.cells.size() != u64{u.nx} * u.nz * u.layers_m.size() * k_wind_place_sectors)
      continue;
    const i64 dx = t.corner_x_mm - u.corner_x_mm, dz = t.corner_z_mm - u.corner_z_mm;
    if (dx % cell_mm != 0 || dz % cell_mm != 0) continue;
    const i64 ui = i + dx / cell_mm, uk = k + dz / cell_mm;
    if (ui < 0 || uk < 0 || ui >= i64{u.nx} || uk >= i64{u.nz}) continue;
    at = static_cast<u32>(uk) * u.nx + static_cast<u32>(ui);
    return &u;
  }
  return nullptr;
}

// The corners round (fx, fz), in cells of `t`. Inside the tile's centres, or with no other tile in
// the view, they are `t`'s own, clamped at its edges (the one-tile form's arithmetic, so a scene of
// one tile samples what it sampled). Past its outer centres, a corner whose cell another tile of
// the view holds is read there, so the sampled field runs across a seam between two tiles as it
// runs between two cells of one; a corner no tile holds is clamped into `t`.
Corners corners_of(const WindFieldView& view, const WindFieldTile& t, f64 fx, f64 fz) noexcept {
  Corners c;
  const bool outside =
      fx < 0.0 || fz < 0.0 || fx > static_cast<f64>(t.nx - 1) || fz > static_cast<f64>(t.nz - 1);
  if (!outside || view.tiles.size() < 2) {
    const f64 cx = std::clamp(fx, 0.0, static_cast<f64>(t.nx - 1));
    const f64 cz = std::clamp(fz, 0.0, static_cast<f64>(t.nz - 1));
    const u32 i0 = static_cast<u32>(cx), k0 = static_cast<u32>(cz);
    const u32 i1 = std::min(i0 + 1, t.nx - 1), k1 = std::min(k0 + 1, t.nz - 1);
    const f64 tx = cx - static_cast<f64>(i0), tz = cz - static_cast<f64>(k0);
    const u32 at[4] = {k0 * t.nx + i0, k0 * t.nx + i1, k1 * t.nx + i0, k1 * t.nx + i1};
    const f64 w[4] = {(1.0 - tx) * (1.0 - tz), tx * (1.0 - tz), (1.0 - tx) * tz, tx * tz};
    for (u32 n = 0; n < 4; ++n)
      c.tile[n] = &t, c.at[n] = at[n], c.w[n] = w[n];
    return c;
  }
  const f64 i0f = std::floor(fx), k0f = std::floor(fz);
  const i64 i0 = static_cast<i64>(i0f), k0 = static_cast<i64>(k0f);
  const f64 tx = fx - i0f, tz = fz - k0f;
  const f64 w[4] = {(1.0 - tx) * (1.0 - tz), tx * (1.0 - tz), (1.0 - tx) * tz, tx * tz};
  for (u32 n = 0; n < 4; ++n) {
    const i64 i = i0 + ((n & 1u) ? 1 : 0), k = k0 + ((n & 2u) ? 1 : 0);
    c.w[n] = w[n];
    c.tile[n] = lattice_tile(view, t, i, k, c.at[n]);
    if (c.tile[n] == nullptr && i >= 0 && k >= 0 && i < i64{t.nx} && k < i64{t.nz}) {
      c.tile[n] = &t;
      c.at[n] = static_cast<u32>(k) * t.nx + static_cast<u32>(i);
    }
    if (c.tile[n] == nullptr) {
      const i64 ci = std::clamp<i64>(i, 0, i64{t.nx} - 1),
                ck = std::clamp<i64>(k, 0, i64{t.nz} - 1);
      c.tile[n] = &t;
      c.at[n] = static_cast<u32>(ck) * t.nx + static_cast<u32>(ci);
    }
  }
  return c;
}

// Slice l's sector s's response at the corners, bilinear, and the largest blending height of the
// four.
Decoded bilinear(const Corners& c, u32 l, u32 s, f64& blend) noexcept {
  Decoded out{0.0, 0.0, 0.0, 0.0};
  blend = 0.0;
  for (u32 n = 0; n < 4; ++n) {
    const WindFieldTile& t = *c.tile[n];
    const Decoded d = decode(t.cells[(l * t.nx * t.nz + c.at[n]) * k_wind_place_sectors + s]);
    out.along += c.w[n] * d.along;
    out.across += c.w[n] * d.across;
    out.up += c.w[n] * d.up;
    out.turbulence += c.w[n] * d.turbulence;
    if (c.at[n] < t.blend_m.size()) blend = std::max(blend, static_cast<f64>(t.blend_m[c.at[n]]));
  }
  return out;
}

// The registry's room: a capability's builder and the stand-ins a test executable registers beside
// it. A registration past it is refused like any other, by a false nobody is made to read, and
// which one is refused is the link's order: with eight places and a ninth name in the renderer's
// tests the capability's own "field" was the one left out, and the cases that ask for it by name
// passed having checked nothing or only a part (roadmap T406). So the room is well over the eleven
// that executable asks for, the most of any, and its wind cases require each registration.
constexpr u32 k_max_wind_field_builders = 16;

struct Registry {
  WindFieldBuilder builders[k_max_wind_field_builders];
  u32 count = 0;
};
Registry& registry() noexcept {
  static Registry r;
  return r;
}

}  // namespace

WindResponse wind_response(const WindFieldView& view, Vec2 to, const WorldPos& place,
                           f64 height_m) noexcept {
  WindResponse r;
  if (view.empty()) return r;
  f64 fx = 0.0, fz = 0.0;
  const WindFieldTile* tile = tile_at(view, place.x, place.z, fx, fz);
  const u32 layers = tile != nullptr ? tile->layers_m.size() : 0u;
  if (tile == nullptr || layers == 0 ||
      tile->cells.size() != u64{tile->nx} * tile->nz * layers * k_wind_place_sectors)
    return r;
  // The slices either side of the height (the first below it, the last above it).
  const f64 above = height_m - static_cast<f64>(tile->ground_y);
  u32 l0 = 0;
  while (l0 + 1 < layers && above > static_cast<f64>(tile->layers_m[l0 + 1]))
    ++l0;
  const u32 l1 = l0 + 1 < layers ? l0 + 1 : l0;
  const f64 h0 = static_cast<f64>(tile->layers_m[l0]), h1 = static_cast<f64>(tile->layers_m[l1]);
  const f64 tl = l1 == l0 || above <= h0 ? 0.0 : above >= h1 ? 1.0 : (above - h0) / (h1 - h0);
  const f64 tx = static_cast<f64>(to.x), tz = static_cast<f64>(to.y);
  const f64 len = std::sqrt(tx * tx + tz * tz);
  if (!(len > 0.0)) return r;
  const f64 ux = tx / len, uz = tz / len;
  // The sector below the direction and the share of the one above it.
  f64 a = std::atan2(uz, ux) * (static_cast<f64>(k_wind_place_sectors) / 6.283185307179586);
  if (a < 0.0) a += static_cast<f64>(k_wind_place_sectors);
  u32 s0 = static_cast<u32>(a);
  if (s0 >= k_wind_place_sectors) s0 = 0;
  const u32 s1 = (s0 + 1) % k_wind_place_sectors;
  f64 blend0 = 0.0, blend1 = 0.0;
  const Corners corners = corners_of(view, *tile, fx, fz);
  const auto slices = [&](u32 s, f64& blend) {
    const Decoded lo = bilinear(corners, l0, s, blend);
    if (tl == 0.0) return lo;
    const Decoded hi = bilinear(corners, l1, s, blend);
    return Decoded{lo.along + (hi.along - lo.along) * tl, lo.across + (hi.across - lo.across) * tl,
                   lo.up + (hi.up - lo.up) * tl,
                   lo.turbulence + (hi.turbulence - lo.turbulence) * tl};
  };
  const Decoded d0 = slices(s0, blend0);
  const Decoded d1 = slices(s1, blend1);
  // Each turned into the world at its sector's centre and blended with the weights that make the
  // two centres sum to the wind's own direction (to = a d0 + b d1), so open air reads 1 along and
  // nothing across at every angle, where a blend linear in the angle turns it by up to 1e-3 and the
  // plain one loses 1.9 % at a sector's middle (the design page).
  f64 x0, z0, x1, z1;
  sector_unit(s0, x0, z0);
  sector_unit(s1, x1, z1);
  const f64 det = x0 * z1 - z0 * x1;  // sin 22.5 degrees
  const f64 a0 = (ux * z1 - uz * x1) / det, a1 = (x0 * uz - z0 * ux) / det;
  const f64 wx = a0 * (d0.along * x0 - d0.across * z0) + a1 * (d1.along * x1 - d1.across * z1);
  const f64 wz = a0 * (d0.along * z0 + d0.across * x0) + a1 * (d1.along * z1 + d1.across * x1);
  const f64 w1 = a1 / (a0 + a1), w0 = 1.0 - w1;
  Decoded d;
  d.along = wx * ux + wz * uz;
  d.across = -wx * uz + wz * ux;
  d.up = w0 * d0.up + w1 * d1.up;
  d.turbulence = w0 * d0.turbulence + w1 * d1.turbulence;
  // Above the last slice and the blending height, to the free wind by twice the larger (the 2.5-D
  // form's choice).
  const f64 hb = std::max(std::max(blend0, blend1), static_cast<f64>(tile->layers_m[layers - 1]));
  const f64 share = above <= hb ? 1.0 : above >= 2.0 * hb ? 0.0 : (2.0 * hb - above) / hb;
  r.along = 1.0 + (d.along - 1.0) * share;
  r.across = d.across * share;
  r.up = d.up * share;
  r.turbulence = 1.0 + (d.turbulence - 1.0) * share;
  r.inside = true;
  return r;
}

WindAreaResponse wind_area_response(const WindFieldView& view, Vec2 to, f64 x0, f64 z0, f64 x1,
                                    f64 z1, f64 height_m, u32 samples_side) noexcept {
  WindAreaResponse out;
  if (view.empty()) return out;
  // The tiles' extent: outside it the free wind holds, which needs no sample.
  f64 step = 4.0;
  f64 tx0 = 1e300, tz0 = 1e300, tx1 = -1e300, tz1 = -1e300;
  for (const WindFieldTile& t : view.tiles) {
    step = std::min(step, static_cast<f64>(t.cell_m));
    const f64 cx = static_cast<f64>(t.corner_x_mm) * 0.001;
    const f64 cz = static_cast<f64>(t.corner_z_mm) * 0.001;
    tx0 = std::min(tx0, cx), tx1 = std::max(tx1, cx + static_cast<f64>(t.cell_m) * t.nx);
    tz0 = std::min(tz0, cz), tz1 = std::max(tz1, cz + static_cast<f64>(t.cell_m) * t.nz);
  }
  const f64 cx0 = std::max(x0, tx0), cx1 = std::min(x1, tx1);
  const f64 cz0 = std::max(z0, tz0), cz1 = std::min(z1, tz1);
  if (!(cx1 > cx0) || !(cz1 > cz0)) return out;
  const f64 whole = (x1 - x0) * (z1 - z0);
  const f64 share = whole > 0.0 ? std::min((cx1 - cx0) * (cz1 - cz0) / whole, 1.0) : 1.0;
  const u32 side = std::max(1u, samples_side);
  const u32 nx = std::clamp(static_cast<u32>(std::ceil((cx1 - cx0) / step)), 1u, side);
  const u32 nz = std::clamp(static_cast<u32>(std::ceil((cz1 - cz0) / step)), 1u, side);
  f64 along = 0.0, across = 0.0, square = 0.0;
  u32 n = 0;
  for (u32 k = 0; k < nz; ++k)
    for (u32 i = 0; i < nx; ++i) {
      const WorldPos p{cx0 + (cx1 - cx0) * (static_cast<f64>(i) + 0.5) / nx, height_m,
                       cz0 + (cz1 - cz0) * (static_cast<f64>(k) + 0.5) / nz};
      const WindResponse r = wind_response(view, to, p, height_m);
      out.inside = out.inside || r.inside;
      along += r.along;
      across += r.across;
      square += r.along * r.along + r.across * r.across;
      ++n;
    }
  out.samples = n;
  // The clipped part's means, and the free wind's (along 1, across 0, speed 1) over the rest.
  out.along = share * (along / n) + (1.0 - share);
  out.across = share * (across / n);
  out.speed = std::sqrt(share * (square / n) + (1.0 - share));
  return out;
}

bool add_wind_field_builder(const WindFieldBuilder& builder) noexcept {
  Registry& r = registry();
  if (builder.name == nullptr || builder.build == nullptr) return false;
  if (r.count >= k_max_wind_field_builders) return false;
  if (find_wind_field_builder(builder.name) != nullptr) return false;
  r.builders[r.count++] = builder;
  return true;
}

const WindFieldBuilder* find_wind_field_builder(std::string_view name) noexcept {
  Registry& r = registry();
  for (u32 n = 0; n < r.count; ++n)
    if (name == r.builders[n].name) return &r.builders[n];
  return nullptr;
}

Vector<std::string_view> wind_field_builder_names() {
  Vector<std::string_view> out;
  Registry& r = registry();
  for (u32 n = 0; n < r.count; ++n)
    out.push_back(r.builders[n].name);
  return out;
}

}  // namespace engine::gfx
