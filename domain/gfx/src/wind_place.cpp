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

// Slice l's sector s's response at (fx, fz) in cells, bilinear between the four centres round it
// (clamped at the tile's edges), and the largest blending height of the four.
Decoded bilinear(const WindFieldTile& t, u32 l, u32 s, f64 fx, f64 fz, f64& blend) noexcept {
  const f64 cx = std::clamp(fx, 0.0, static_cast<f64>(t.nx - 1));
  const f64 cz = std::clamp(fz, 0.0, static_cast<f64>(t.nz - 1));
  const u32 i0 = static_cast<u32>(cx), k0 = static_cast<u32>(cz);
  const u32 i1 = std::min(i0 + 1, t.nx - 1), k1 = std::min(k0 + 1, t.nz - 1);
  const f64 tx = cx - static_cast<f64>(i0), tz = cz - static_cast<f64>(k0);
  const u32 at[4] = {k0 * t.nx + i0, k0 * t.nx + i1, k1 * t.nx + i0, k1 * t.nx + i1};
  const f64 w[4] = {(1.0 - tx) * (1.0 - tz), tx * (1.0 - tz), (1.0 - tx) * tz, tx * tz};
  Decoded out{0.0, 0.0, 0.0, 0.0};
  blend = 0.0;
  for (u32 n = 0; n < 4; ++n) {
    const Decoded d = decode(t.cells[(l * t.nx * t.nz + at[n]) * k_wind_place_sectors + s]);
    out.along += w[n] * d.along;
    out.across += w[n] * d.across;
    out.up += w[n] * d.up;
    out.turbulence += w[n] * d.turbulence;
    if (at[n] < t.blend_m.size()) blend = std::max(blend, static_cast<f64>(t.blend_m[at[n]]));
  }
  return out;
}

struct Registry {
  WindFieldBuilder builders[8];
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
  const auto slices = [&](u32 s, f64& blend) {
    const Decoded lo = bilinear(*tile, l0, s, fx, fz, blend);
    if (tl == 0.0) return lo;
    const Decoded hi = bilinear(*tile, l1, s, fx, fz, blend);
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
  if (builder.name == nullptr || builder.build == nullptr || r.count >= 8) return false;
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
