// The town setting's pictures (town_kit_pictures.h).
#include "town_kit_pictures.h"

#include <core/hash/hash.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace engine::content::kit {

namespace {

struct Look {
  const char* name;
  u32 colors;
  f64 r, g, b;  // the first colour; the others are tints of it
  u32 rows, columns;
  bool staggered;
  f64 joint;   // of a unit's side; 0: no units
  f64 grain;   // how much the noise moves the colour
  f64 relief;  // the units' height, of the picture's side
  f64 roughness;
};

constexpr Look k_looks[] = {
    {"plaster", 8, 0.78, 0.72, 0.62, 2, 1, false, 0.00, 0.16, 0.002, 0.85},
    {"render", 3, 0.62, 0.59, 0.54, 2, 2, false, 0.00, 0.30, 0.004, 0.90},
    {"rubble", 3, 0.52, 0.49, 0.43, 8, 6, true, 0.14, 0.35, 0.012, 0.88},
    {"ashlar", 3, 0.64, 0.60, 0.52, 4, 2, true, 0.04, 0.25, 0.006, 0.80},
    {"brick", 4, 0.52, 0.25, 0.19, 16, 6, true, 0.10, 0.30, 0.005, 0.86},
    {"timber", 4, 0.36, 0.26, 0.17, 2, 8, false, 0.05, 0.40, 0.004, 0.75},
    {"plank", 3, 0.44, 0.34, 0.23, 2, 10, false, 0.06, 0.35, 0.004, 0.78},
    {"tile", 3, 0.55, 0.28, 0.18, 14, 10, true, 0.08, 0.28, 0.010, 0.82},
    {"slate", 2, 0.30, 0.32, 0.36, 12, 8, true, 0.05, 0.30, 0.006, 0.60},
    {"thatch", 2, 0.52, 0.43, 0.27, 6, 24, true, 0.10, 0.45, 0.012, 0.95},
    {"shingle", 2, 0.42, 0.36, 0.30, 14, 12, true, 0.07, 0.35, 0.007, 0.88},
    {"shutter", 4, 0.24, 0.36, 0.32, 20, 2, false, 0.08, 0.12, 0.005, 0.55},
    {"lead", 1, 0.40, 0.42, 0.45, 2, 4, false, 0.03, 0.12, 0.003, 0.50},
    {"iron", 1, 0.18, 0.17, 0.17, 4, 4, false, 0.03, 0.20, 0.003, 0.55},
    {"glass", 1, 0.16, 0.20, 0.22, 6, 4, false, 0.06, 0.05, 0.003, 0.15},
    {"moss", 1, 0.30, 0.34, 0.20, 2, 2, false, 0.00, 0.50, 0.008, 0.95},
    {"cobble", 1, 0.42, 0.40, 0.36, 10, 10, true, 0.16, 0.35, 0.012, 0.84},
    {"paving", 1, 0.50, 0.48, 0.44, 6, 4, true, 0.05, 0.25, 0.005, 0.80},
};
static_assert(sizeof(k_looks) / sizeof(k_looks[0]) == k_family_count);

// A family's pattern, a value a texel: its height, of the picture's side, and how light it is.
struct Pattern {
  std::vector<f64> height;
  std::vector<f64> light;
  std::vector<f64> open;  // 0 in a joint, 1 on a unit: what the sky reaches
};

void draw_pattern(u32 family, u32 side, Pattern& p) {
  const Look& look = k_looks[family];
  const usize count = static_cast<usize>(side) * side;
  p.height.resize(count);
  p.light.resize(count);
  p.open.resize(count);
  for (u32 y = 0; y < side; ++y)
    for (u32 x = 0; x < side; ++x) {
      const f64 u = (static_cast<f64>(x) + 0.5) / static_cast<f64>(side);
      const f64 v = (static_cast<f64>(y) + 0.5) / static_cast<f64>(side);
      const f64 rv = v * static_cast<f64>(look.rows);
      const u32 row = static_cast<u32>(rv);
      const f64 cu =
          u * static_cast<f64>(look.columns) + (look.staggered && (row & 1u) != 0 ? 0.5 : 0.0);
      const u32 column = static_cast<u32>(cu);
      const f64 in_v = rv - static_cast<f64>(row);
      const f64 in_u = cu - static_cast<f64>(column);
      // A unit rises from its joint over a joint's width, and falls to the next one as far.
      f64 open = 1.0;
      if (look.joint > 0.0) {
        const f64 from_u = std::min(in_u - look.joint, 1.0 - in_u);
        const f64 from_v = std::min(in_v - look.joint, 1.0 - in_v);
        open = clamp01(std::min(from_u, from_v) / look.joint);
      }
      const f64 unit = unit_hash(column % look.columns, row, 500u + family);
      const f64 noise = noise2(u, v, 64, 600u + family);
      const usize at = static_cast<usize>(y) * side + x;
      p.height[at] = look.relief * (open * (0.7 + 0.15 * unit) + 0.15 * noise);
      p.light[at] = (0.6 + 0.4 * open) * (look.joint > 0.0 ? 0.85 + 0.3 * unit : 1.0) *
                    (1.0 - 0.5 * look.grain + look.grain * noise);
      p.open[at] = open;
    }
}

bool put_picture(const std::string& dir, const std::string& name, const Image& image, u64& hash,
                 std::string& error) {
  hash = hash_bytes(image.rgba.data(), image.rgba.size(), hash);
  return write_image(dir, name.c_str(), image, error);
}

std::string color_name(u32 family, u32 color) {
  return std::string(k_looks[family].name) + "-" + std::to_string(color);
}

}  // namespace

u32 family_colors(u32 family) { return k_looks[family].colors; }

u32 first_material(u32 family) {
  u32 first = 0;
  for (u32 f = 0; f < family; ++f)
    first += k_looks[f].colors;
  return first;
}

u32 town_material_count() { return first_material(k_family_count); }

u32 town_picture_count() { return town_material_count() + 2u * k_family_count; }

Material town_material(u32 index) {
  u32 family = 0;
  while (family + 1 < k_family_count && index >= first_material(family + 1))
    ++family;
  Material m;
  m.name = color_name(family, index - first_material(family));
  m.image = m.name + ".png";
  m.normal = std::string(k_looks[family].name) + "-normal.png";
  m.surface = std::string(k_looks[family].name) + "-surface.png";
  m.roughness = 1.0;  // the surface picture holds it
  return m;
}

bool write_town_pictures(const std::string& dir, u32 side, u64& hash, std::string& error) {
  Pattern pattern;
  Image image;
  image.resize(side, side);
  const f64 slope = 0.5 * static_cast<f64>(side);
  for (u32 family = 0; family < k_family_count; ++family) {
    const Look& look = k_looks[family];
    draw_pattern(family, side, pattern);
    auto at = [side](u32 x, u32 y) { return static_cast<usize>(y) * side + x; };
    for (u32 color = 0; color < look.colors; ++color) {
      // The first is the table's; each other is lighter or darker and leans to a hue of its own.
      f64 tint[3] = {1.0, 1.0, 1.0};
      for (u32 k = 0; k < 3 && color != 0; ++k)
        tint[k] =
            0.7 + 0.35 * unit_hash(color, 700u, family) + 0.15 * unit_hash(color, 701u + k, family);
      for (u32 y = 0; y < side; ++y)
        for (u32 x = 0; x < side; ++x) {
          const f64 l = pattern.light[at(x, y)];
          image.put(x, y, look.r * tint[0] * l, look.g * tint[1] * l, look.b * tint[2] * l, 1.0);
        }
      if (!put_picture(dir, color_name(family, color) + ".png", image, hash, error)) return false;
    }
    // Tangent space with green up the picture, whose rows run down.
    for (u32 y = 0; y < side; ++y)
      for (u32 x = 0; x < side; ++x) {
        const f64 across =
            pattern.height[at((x + 1) % side, y)] - pattern.height[at((x + side - 1) % side, y)];
        const f64 down =
            pattern.height[at(x, (y + 1) % side)] - pattern.height[at(x, (y + side - 1) % side)];
        const V3 n = unit(V3{-across * slope, down * slope, 1.0});
        image.put(x, y, 0.5 + 0.5 * n.x, 0.5 + 0.5 * n.y, 0.5 + 0.5 * n.z, 1.0);
      }
    if (!put_picture(dir, std::string(look.name) + "-normal.png", image, hash, error)) return false;
    // glTF's: occlusion in red, roughness in green, metalness in blue.
    for (u32 y = 0; y < side; ++y)
      for (u32 x = 0; x < side; ++x) {
        const f64 open = pattern.open[at(x, y)];
        image.put(x, y, 0.6 + 0.4 * open, look.roughness + 0.1 * (1.0 - open), 0.0, 1.0);
      }
    if (!put_picture(dir, std::string(look.name) + "-surface.png", image, hash, error))
      return false;
  }
  return true;
}

}  // namespace engine::content::kit
