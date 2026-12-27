// engine-content town-kit: a town's static meshes as files, and a scene that places them
// (docs/experiments/static-town.md; docs/subsystems/apps.md, "engine-content"; roadmap W433).
//
//   town-kit <directory> [--setting ceiling|town] [--meshes <n>] [--seed <n>] [--picture-side <n>]
//
// **Two settings.** `ceiling`, the default, is several thousand distinct meshes of a few parts,
// each placed once: more files than a town has. `town` is a town's shape: about 150 meshes placed
// about 5,000 times, most of them houses of ten to fourteen material parts, over a library of
// pictures they share (town_kit_pictures.h).
//
// **Why files, and why distinct.** What a town of bought pieces costs before its first frame is
// the import path's: a glTF read, a content build and a cache entry a mesh, then a container read,
// merged and uploaded a mesh. A run-time generator goes round all of it, and one mesh placed a
// thousand times asks for it once. So every mesh here is a `.gltf` and a `.bin` of its own whose
// bytes no other has.
//
// **A mesh** is the surface of a box on a lattice of whole cells, pushed in and out: courses, a
// slow noise, recessed panels. A position is a function of the lattice point and of nothing else,
// so two material parts that meet at a point write the same three floats there, and the whole is
// watertight however its cells are dealt to parts. The parts are what a building piece has: a
// body, a plinth (whose top edge is straight or stepped, as quoins are), a cap that may turn over
// the top edge, and panels, with or without a trim round them; a town's house has beside them a
// ground storey, a door, corner stones, a band, eaves and up to four more. So borders run straight,
// in steps and in closed loops, across a smooth face and along a hard edge: the cases a simplifier
// must hold between two materials.
//
// **The same bytes everywhere**: kit_gltf.h's rule. Mesh `i` is a function of the seed and `i`,
// so a kit of n is the first n of a larger one and a test can hold a small one.
//
// The folder is whole when kit.json says `complete`: it is written first without and last with it.
#include "content_commands.h"
#include "kit_gltf.h"
#include "town_kit_pictures.h"

#include <core/base/types.h>
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace engine::content {

namespace {

using namespace kit;

constexpr int k_exit_ok = 0;
constexpr int k_exit_error = 1;
constexpr int k_exit_usage = 2;

// Raised when a change moves any byte of a kit, of either setting: a folder made before it is made
// again. A kit on disk is taken for the one asked for by its record's version, setting, counts and
// seed alone (`standing_kit`), so this number is all that tells an old build's kit from a new
// one's.
constexpr u32 k_town_kit_version = 1;
constexpr u32 k_default_seed = 433;
constexpr u32 k_default_side = 256;

// --- the two settings -------------------------------------------------------------------------

struct Range {
  f64 lo = 0.0;
  f64 hi = 0.0;
};

// What a piece is built as: which parts it has and where they lie.
enum class Form : u32 { Shell, Bay, Element, Fitting, House, Small };

// A class of piece: its share of a setting's group of meshes, how often each of them is placed, the
// triangles aimed at (`triangles` doubled up to `octaves - 1` times, then up to twice that: each
// octave as likely as the next), and its size in metres.
struct PieceClass {
  const char* name;
  Form form;
  u32 first;  // of the group
  u32 share;
  u32 copies;
  f64 triangles;
  u32 octaves;
  Range width, height, depth;
};

// Chosen, not surveyed (docs/experiments/static-town.md, "The ceiling's spread").
constexpr PieceClass k_ceiling_classes[] = {
    {"shell", Form::Shell, 0, 7, 1, 8192.0, 2, {6.0, 12.0}, {4.0, 12.0}, {6.0, 12.0}},
    {"bay", Form::Bay, 7, 18, 1, 4096.0, 1, {3.0, 6.0}, {2.5, 4.0}, {0.3, 0.6}},
    {"element", Form::Element, 25, 30, 1, 1024.0, 2, {0.8, 2.0}, {1.0, 2.6}, {0.4, 1.0}},
    {"fitting", Form::Fitting, 55, 45, 1, 256.0, 2, {0.3, 1.2}, {0.3, 1.2}, {0.2, 0.8}},
};
// From figures counted on one town's corner and planned for the whole of it (the same page, "The
// town's spread"): 115 houses, 5 landmarks and 30 small pieces in 150, placed 5,010 times.
constexpr PieceClass k_town_classes[] = {
    {"house", Form::House, 0, 23, 13, 5300.0, 2, {6.0, 12.0}, {6.0, 11.0}, {7.0, 12.0}},
    {"landmark", Form::House, 23, 1, 1, 18750.0, 3, {14.0, 30.0}, {10.0, 28.0}, {14.0, 30.0}},
    {"small", Form::Small, 24, 6, 117, 150.0, 2, {0.3, 3.0}, {0.4, 2.4}, {0.3, 1.2}},
};
constexpr u32 k_most_classes = 4;

struct Setting {
  const char* name;
  const PieceClass* classes;
  u32 class_count;
  u32 group;     // the shares are of this many meshes
  u32 stride;    // shares no factor with it, so a group of meshes holds each place once
  u32 meshes;    // when none is asked for
  bool library;  // the town's pictures (town_kit_pictures.h), or the eight below
};

constexpr Setting k_settings[] = {
    // The first four meshes already hold every class.
    {"ceiling", k_ceiling_classes, 4, 100, 37, 4000, false},
    // The first twelve do; the first three are two houses and a small piece.
    {"town", k_town_classes, 3, 30, 13, 150, true},
};

// `first` is where a class starts and `share` how far it goes, so a table says one spread twice.
constexpr bool shares_add_up(const Setting& setting) {
  u32 at = 0;
  for (u32 c = 0; c < setting.class_count; ++c) {
    if (setting.classes[c].first != at) return false;
    at += setting.classes[c].share;
  }
  return at == setting.group;
}
static_assert(shares_add_up(k_settings[0]) && shares_add_up(k_settings[1]));

// Mesh i's place in its group, whatever the seed.
u32 place_of(const Setting& setting, u32 index) {
  return (index % setting.group) * setting.stride % setting.group;
}

u32 class_of(const Setting& setting, u32 place) {
  u32 c = 0;
  while (c + 1 < setting.class_count && place >= setting.classes[c + 1].first)
    ++c;
  return c;
}

// --- a piece ----------------------------------------------------------------------------------

// The first five are every form's; the others a house's.
enum Part : u32 {
  k_body,
  k_plinth,
  k_cap,
  k_panel,
  k_trim,
  k_ground_wall,
  k_eaves,
  k_door,
  k_corner,
  k_band,
  k_surround,
  k_gable,
  k_ridge,
  k_damp,
  k_part_count
};
constexpr u32 k_optional_parts[] = {k_surround, k_gable, k_ridge, k_damp};
constexpr u32 k_optional_count = 4;

// The choices drawn from a seed and a mesh's index, a number each (`dice`). A block of them starts
// where the one before it ends, so no two choices are one draw.
enum Draw : u32 {
  k_draw_seed = 1,
  k_draw_width,
  k_draw_height,
  k_draw_depth,
  k_draw_triangles,
  k_draw_octave,
  k_draw_variant,
  k_draw_omitted,                                 // how many of a house's optional parts it lacks
  k_draw_first_omitted,                           // and from which
  k_draw_look = 20,                               // a part each: which picture, or which family
  k_draw_variety = k_draw_look + k_part_count,    // a part each: which of a family's colours
  k_draw_factor = k_draw_variety + k_part_count,  // four a part: the colour's three, the roughness
  k_draw_turn = k_draw_factor + 4 * k_part_count  // a copy each, so nothing comes after it
};

struct Piece {
  u32 kind = 0;  // its class in the setting
  Form form = Form::Shell;
  u32 seed = 0;
  f64 size[3] = {1.0, 1.0, 1.0};
  u32 cells[3] = {4, 4, 2};
  f64 cell = 0.25;     // metres, about: the lattice's pitch
  u32 plinth = 0;      // rows of it; 0: none
  u32 step = 0;        // cells a step of its top edge; 0: straight
  bool cap = false;    // the top face
  bool lip = false;    // and the row under it
  u32 openings_x = 0;  // panels across the front (and the back of a shell); 0: none
  u32 openings_z = 0;  // across a shell's two ends
  u32 storeys = 1;     // rows of panels
  bool trim = false;
  u32 course = 0;  // rows between two joints; 0: none
  // A house's own.
  u32 band = 0;                 // the row where the ground storey ends and the band starts
  u32 band_rows = 0;            // and its height
  u32 corner = 0;               // cells of the corner stones; every other pair of rows is one wider
  bool has[k_part_count] = {};  // of the optional parts
};

// `what` names the choice, so a choice added later moves no other.
f64 dice(u32 seed, u32 index, u32 what) { return unit_hash(index, what, seed); }

f64 within(Range r, f64 t) { return r.lo + (r.hi - r.lo) * t; }

u32 cells_along(f64 length, f64 cell, u32 least) {
  const u32 n = static_cast<u32>(length / cell + 0.5);
  return n < least ? least : n;
}

// As many openings along `length` metres of `cells` cells as stand a storey apart, each with the
// five cells a panel in its trim takes, and at least one.
u32 openings_along(f64 length, u32 cells) {
  const u32 wanted = static_cast<u32>(length / 3.2);
  return std::max(1u, std::min(wanted, cells / 5u));
}

// A house of ten to fourteen parts, most of them thirteen. Every row and column below is there from
// twelve cells an axis up, which `make_piece` gives a house at least, so no part it has is empty:
// a plinth and its step, the damp row over them, two rows or more of ground storey, the band, five
// rows or more of upper storey and the eaves.
void make_house(Piece& p, u32 seed, u32 index) {
  const u32 rows = p.cells[1];
  p.plinth = rows / 12u;
  p.step = 2;
  p.cap = p.lip = true;
  p.trim = true;
  p.band = std::max(p.plinth + 4u, rows * 2u / 5u);
  p.band_rows = std::max(1u, rows / 24u);
  p.corner = std::max(1u, std::min(p.cells[0], p.cells[2]) / 16u);
  const u32 edges = 2u * (p.corner + 1u);
  const u32 upper = rows - 1u - p.band - p.band_rows;
  p.openings_x = openings_along(p.size[0], p.cells[0] - edges);
  p.openings_z = openings_along(p.size[2], p.cells[2] - edges);
  p.storeys = openings_along(static_cast<f64>(upper) * p.cell, upper);
  const f64 t = dice(seed, index, k_draw_omitted);
  const u32 omitted = t < 0.15 ? 0u : (t < 0.75 ? 1u : (t < 0.87 ? 2u : (t < 0.95 ? 3u : 4u)));
  const u32 first = hash3(index, k_draw_first_omitted, seed) % k_optional_count;
  for (u32 i = 0; i < k_optional_count; ++i)
    p.has[k_optional_parts[(first + i) % k_optional_count]] = i >= omitted;
}

Piece make_piece(const Setting& setting, u32 seed, u32 index) {
  Piece p;
  p.kind = class_of(setting, place_of(setting, index));
  p.seed = hash3(index, k_draw_seed, seed);
  const PieceClass& c = setting.classes[p.kind];
  p.form = c.form;
  p.size[0] = within(c.width, dice(seed, index, k_draw_width));
  p.size[1] = within(c.height, dice(seed, index, k_draw_height));
  p.size[2] = within(c.depth, dice(seed, index, k_draw_depth));
  f64 triangles = c.triangles * (1.0 + dice(seed, index, k_draw_triangles));
  const u32 octave =
      static_cast<u32>(dice(seed, index, k_draw_octave) * static_cast<f64>(c.octaves));
  for (u32 o = 0; o < octave; ++o)
    triangles *= 2.0;
  // The surface over half the triangles is a cell's area.
  const f64 half = p.size[0] * p.size[1] + p.size[1] * p.size[2] + p.size[2] * p.size[0];
  p.cell = std::sqrt(4.0 * half / triangles);
  const bool house = p.form == Form::House;
  p.cells[0] = cells_along(p.size[0], p.cell, house ? 12u : 4u);
  p.cells[1] = cells_along(p.size[1], p.cell, house ? 12u : 4u);
  p.cells[2] = cells_along(p.size[2], p.cell, house ? 12u : 2u);

  const u32 variant = hash3(index, k_draw_variant, seed) % 4u;
  const u32 rows = p.cells[1];
  p.course = std::max(3u, rows / 6u);
  if (house) {
    make_house(p, seed, index);
  } else if (p.form == Form::Small) {
    p.plinth = 1;
    p.step = variant == 2u ? 1u : 0u;
    p.cap = variant != 1u;
    p.lip = variant == 3u;
    p.openings_x = variant >= 2u ? 1u : 0u;
  } else if (p.form == Form::Shell) {
    p.plinth = std::max(1u, rows / 8u);
    p.step = 2;
    p.cap = p.lip = true;
    p.trim = true;
    p.openings_x = std::max(1u, static_cast<u32>(p.size[0] / 3.2));
    p.openings_z = std::max(1u, static_cast<u32>(p.size[2] / 3.2));
    p.storeys = std::max(1u, static_cast<u32>(p.size[1] / 3.2));
  } else if (p.form == Form::Bay) {
    p.plinth = std::max(1u, rows / 6u);
    p.step = variant < 2u ? 0u : 2u;
    p.cap = p.lip = (variant & 1u) != 0;
    p.trim = true;
    p.openings_x = 1;
  } else if (p.form == Form::Element) {
    p.plinth = std::max(1u, rows / 6u);
    p.step = variant < 2u ? 0u : 1u;
    p.cap = true;
    p.lip = (variant & 1u) != 0;
    p.openings_x = (variant & 1u) != 0 ? 1u : 0u;
  } else {
    p.plinth = variant != 0u ? 1u : 0u;
    p.step = variant == 2u ? 1u : 0u;
    p.cap = variant != 1u;
    p.lip = variant == 3u;
  }
  return p;
}

struct Along {
  bool panel = false;
  bool ring = false;  // the panel or the trim round it
};

// Whether cell `at` of `count` is in one of `openings` equal bays' panel, along one axis.
Along along(u32 at, u32 count, u32 openings, bool trim) {
  Along r;
  if (openings == 0) return r;
  const u32 bay = count / openings;
  if (bay == 0 || at / bay >= openings) return r;
  const u32 in = at % bay;
  const u32 frame = trim ? std::max(1u, bay / 8u) : 0u;
  const u32 margin = std::max(1u, bay / 5u) + frame;
  if (bay <= 2 * margin) return r;
  r.panel = in >= margin && in < bay - margin;
  r.ring = in >= margin - frame && in < bay - margin + frame;
  return r;
}

// `side_part` of a house. From the ground: a door in the front, in a surround of a cell; the
// plinth; the corner stones up to the eaves; the ground storey, its lowest rows damp on the back;
// the band; the upper storeys with their windows, a material of its own on the two ends; the eaves.
u32 house_part(const Piece& p, u32 axis, bool positive, u32 across, u32 row) {
  const u32 rows = p.cells[1];
  const u32 n = p.cells[axis == 2 ? 0 : 2];
  if (row + 1 == rows) return k_eaves;
  if (axis == 2 && positive && row < p.band) {
    const u32 half = std::max(1u, n / 12u);
    const u32 from = n / 2u - half;
    const u32 to = n / 2u + half;
    if (row + 1 < p.band && across >= from && across < to) return k_door;
    if (p.has[k_surround] && across + 1 >= from && across < to + 1) return k_surround;
  }
  if (row < p.plinth + ((across / p.step) % 2u == 0 ? 1u : 0u)) return k_plinth;
  const u32 stone = p.corner + ((row - p.plinth) / 2u) % 2u;
  if (across < stone || across + stone >= n) return k_corner;
  if (row < p.band) {
    if (p.has[k_damp] && axis == 2 && !positive && row < p.plinth + 2) return k_damp;
    return k_ground_wall;
  }
  const u32 upper = p.band + p.band_rows;
  if (row < upper) return k_band;
  const u32 edge = p.corner + 1;
  if (across >= edge && across + edge < n) {
    const Along h =
        along(across - edge, n - 2 * edge, axis == 2 ? p.openings_x : p.openings_z, p.trim);
    const Along v = along(row - upper, rows - 1 - upper, p.storeys, p.trim);
    if (h.panel && v.panel) return k_panel;
    if (h.ring && v.ring) return k_trim;
  }
  return axis == 0 && p.has[k_gable] ? k_gable : k_body;
}

// The part of cell (z, x) of a house's top: the eaves turn over its rim, and a ridge runs along it.
u32 roof_part(const Piece& p, u32 z, u32 x) {
  const u32 nz = p.cells[2];
  if (z == 0 || x == 0 || z + 1 == nz || x + 1 == p.cells[0]) return k_eaves;
  const u32 half = std::max(1u, nz / 24u);
  return p.has[k_ridge] && z + half >= nz / 2u && z < nz / 2u + half ? k_ridge : k_cap;
}

// The part a cell of an upright face belongs to: axis 0 for the two ends, 2 for the front and back,
// `across` counted along the face's other horizontal axis and `row` from the ground.
u32 side_part(const Piece& p, u32 axis, bool positive, u32 across, u32 row) {
  if (p.form == Form::House) return house_part(p, axis, positive, across, row);
  const u32 rows = p.cells[1];
  if (p.lip && row + 1 == rows) return k_cap;
  const u32 plinth_top = p.plinth + (p.step != 0 ? 1u : 0u);
  if (p.plinth != 0) {
    const bool high = p.step != 0 && (across / p.step) % 2u == 0;
    if (row < p.plinth + (high ? 1u : 0u)) return k_plinth;
  }
  u32 openings = 0;
  if (axis == 2)
    openings = positive || p.form == Form::Shell ? p.openings_x : 0u;
  else
    openings = p.openings_z;
  const u32 top = rows - (p.lip ? 1u : 0u);
  if (openings == 0 || row < plinth_top || row >= top) return k_body;
  const Along h = along(across, p.cells[axis == 2 ? 0 : 2], openings, p.trim);
  const Along v = along(row - plinth_top, top - plinth_top, p.storeys, p.trim);
  if (h.panel && v.panel) return k_panel;
  return h.ring && v.ring ? k_trim : k_body;
}

// The part of cell (a, b) of a face, a along axis + 1 and b along axis + 2.
u32 face_part(const Piece& p, u32 axis, bool positive, u32 a, u32 b) {
  if (axis == 1) {
    if (positive && p.form == Form::House) return roof_part(p, a, b);
    if (positive) return p.cap ? k_cap : k_body;
    return p.plinth != 0 ? k_plinth : k_body;
  }
  return axis == 2 ? side_part(p, axis, positive, a, b) : side_part(p, axis, positive, b, a);
}

// Value noise in space, 0 to 1, a cell of it a unit.
f64 noise3(f64 x, f64 y, f64 z, u32 seed) {
  const f64 fx = std::floor(x);
  const f64 fy = std::floor(y);
  const f64 fz = std::floor(z);
  const u32 ix = static_cast<u32>(static_cast<i64>(fx));
  const u32 iy = static_cast<u32>(static_cast<i64>(fy));
  const u32 iz = static_cast<u32>(static_cast<i64>(fz));
  const f64 tx = smooth(x - fx);
  const f64 ty = smooth(y - fy);
  const f64 tz = smooth(z - fz);
  f64 layer[2] = {0.0, 0.0};
  for (u32 k = 0; k < 2; ++k) {
    const u32 s = hash3(iz + k, 9u, seed);
    const f64 a = unit_hash(ix, iy, s);
    const f64 b = unit_hash(ix + 1, iy, s);
    const f64 c = unit_hash(ix, iy + 1, s);
    const f64 d = unit_hash(ix + 1, iy + 1, s);
    const f64 e = a + (b - a) * tx;
    const f64 f = c + (d - c) * tx;
    layer[k] = e + (f - e) * ty;
  }
  return layer[0] + (layer[1] - layer[0]) * tz;
}

// Whether a lattice point is inside a panel, its four cells all the panel's.
bool inside_panel(const Piece& p, const u32 at[3]) {
  const bool on_x = at[0] == 0 || at[0] == p.cells[0];
  const bool on_z = at[2] == 0 || at[2] == p.cells[2];
  if (on_x == on_z || at[1] == 0 || at[1] == p.cells[1]) return false;
  const u32 axis = on_x ? 0 : 2;
  const u32 across = on_x ? at[2] : at[0];
  const bool positive = at[axis] != 0;
  // Panels are rectangles a cell apart at least, so the two opposite cells decide it.
  return side_part(p, axis, positive, across - 1, at[1] - 1) == k_panel &&
         side_part(p, axis, positive, across, at[1]) == k_panel;
}

// **The one rule that makes the parts meet**: a surface point's place, from its lattice point
// alone. It moves along the sum of the outward axes of the faces it is on, by less than a cell; the
// ground row does not move down, so the piece stands on y = 0.
V3 surface_point(const Piece& p, const u32 at[3]) {
  f64 q[3] = {0.0, 0.0, 0.0};
  f64 out[3] = {0.0, 0.0, 0.0};
  for (u32 k = 0; k < 3; ++k) {
    q[k] = static_cast<f64>(at[k]) / static_cast<f64>(p.cells[k]) * p.size[k];
    out[k] = at[k] == 0 ? -1.0 : (at[k] == p.cells[k] ? 1.0 : 0.0);
  }
  if (at[1] == 0) out[1] = 0.0;
  const f64 wave = 1.0 / (4.0 * p.cell);
  f64 push = 0.15 * p.cell * (2.0 * noise3(q[0] * wave, q[1] * wave, q[2] * wave, p.seed) - 1.0);
  if (at[1] != 0 && at[1] != p.cells[1] && at[1] % p.course == 0) push -= 0.2 * p.cell;
  if (inside_panel(p, at)) push -= 0.5 * p.cell;
  return V3{q[0] - 0.5 * p.size[0] + out[0] * push, q[1] + out[1] * push,
            q[2] - 0.5 * p.size[2] + out[2] * push};
}

// --- materials --------------------------------------------------------------------------------

struct Look {
  const char* file;
  f64 r, g, b;
  u32 rows, columns;
  bool staggered;
  f64 joint;  // of a unit's side
  f64 grain;
};

// The ceiling's: eight pictures shared by every mesh. A town's pieces share their sets, and a
// picture a mesh would make this a test of texture bytes instead.
constexpr Look k_looks[] = {
    {"ashlar.png", 0.62, 0.58, 0.50, 4, 2, true, 0.04, 0.25},
    {"brick.png", 0.50, 0.24, 0.18, 16, 6, true, 0.10, 0.30},
    {"plaster.png", 0.74, 0.70, 0.62, 2, 1, false, 0.00, 0.18},
    {"timber.png", 0.38, 0.27, 0.17, 2, 8, false, 0.05, 0.40},
    {"slate.png", 0.28, 0.30, 0.34, 12, 8, true, 0.05, 0.30},
    {"metal.png", 0.42, 0.43, 0.44, 2, 2, false, 0.02, 0.10},
    {"cobble.png", 0.40, 0.38, 0.35, 10, 10, true, 0.16, 0.35},
    {"paving.png", 0.48, 0.46, 0.42, 6, 4, true, 0.05, 0.25},
};
constexpr u32 k_look_count = sizeof(k_looks) / sizeof(k_looks[0]);
constexpr u32 k_paving_look = 7;

// Of the parts a ceiling mesh may have.
constexpr u32 k_part_looks[][3] = {
    {0, 1, 2},  // body
    {0, 6, 1},  // plinth
    {4, 5, 7},  // cap
    {3, 2, 5},  // panel
    {3, 0, 5},  // trim
};
constexpr const char* k_part_names[] = {"body", "plinth", "cap", "panel", "trim"};
static_assert(sizeof(k_part_looks) / sizeof(k_part_looks[0]) == k_ground_wall);

// What a town's part may be made of. Three families hold more colours together than a house has
// other parts that could take one of them, so every part finds a material none of the others has.
constexpr u32 k_part_families[k_part_count][3] = {
    {k_plaster, k_render, k_brick},   // body
    {k_rubble, k_ashlar, k_cobble},   // plinth
    {k_tile, k_slate, k_thatch},      // cap
    {k_shutter, k_glass, k_plank},    // panel
    {k_timber, k_ashlar, k_plank},    // trim
    {k_ashlar, k_rubble, k_brick},    // ground wall
    {k_timber, k_plank, k_lead},      // eaves
    {k_plank, k_timber, k_iron},      // door
    {k_ashlar, k_brick, k_timber},    // corner
    {k_timber, k_ashlar, k_plank},    // band
    {k_ashlar, k_timber, k_brick},    // surround
    {k_shingle, k_plaster, k_slate},  // gable
    {k_tile, k_lead, k_thatch},       // ridge
    {k_moss, k_render, k_plaster},    // damp
};

void draw_look(Image& image, u32 index, u32 n) {
  const Look& look = k_looks[index];
  image.resize(n, n);
  for (u32 y = 0; y < n; ++y)
    for (u32 x = 0; x < n; ++x) {
      const f64 u = (static_cast<f64>(x) + 0.5) / static_cast<f64>(n);
      const f64 v = (static_cast<f64>(y) + 0.5) / static_cast<f64>(n);
      const f64 rv = v * static_cast<f64>(look.rows);
      const u32 row = static_cast<u32>(rv);
      const f64 cu =
          u * static_cast<f64>(look.columns) + (look.staggered && (row & 1u) != 0 ? 0.5 : 0.0);
      const u32 column = static_cast<u32>(cu);
      const f64 in_v = rv - static_cast<f64>(row);
      const f64 in_u = cu - static_cast<f64>(column);
      const bool joint = in_u < look.joint || in_v < look.joint;
      const f64 unit_tint = 0.85 + 0.3 * unit_hash(column % look.columns, row, 50u + index);
      const f64 grain = 1.0 - 0.5 * look.grain + look.grain * noise2(u, v, 64, 60u + index);
      const f64 l = (joint ? 0.6 : unit_tint) * grain;
      image.put(x, y, look.r * l, look.g * l, look.b * l, 1.0);
    }
}

Material part_material(u32 seed, u32 index, u32 part) {
  const u32 look = k_part_looks[part][hash3(index, k_draw_look + part, seed) % 3u];
  Material m;
  m.name = k_part_names[part];
  m.image = k_looks[look].file;
  for (u32 k = 0; k < 3; ++k)
    m.color[k] = 0.7 + 0.3 * dice(seed, index, k_draw_factor + part * 4u + k);
  m.roughness = 0.6 + 0.35 * dice(seed, index, k_draw_factor + part * 4u + 3u);
  return m;
}

// The library's material for a town's part, by its number: the family and the colour drawn, or the
// next of the part's families' colours that no part of this mesh has yet.
u32 library_material(u32 seed, u32 index, u32 part, const std::vector<u32>& taken) {
  const u32 family = hash3(index, k_draw_look + part, seed) % 3u;
  const u32 color = hash3(index, k_draw_variety + part, seed);
  u32 m = 0;
  for (u32 f = 0; f < 3; ++f) {
    const u32 of = k_part_families[part][(family + f) % 3u];
    for (u32 c = 0; c < family_colors(of); ++c) {
      m = first_material(of) + (color + c) % family_colors(of);
      if (std::find(taken.begin(), taken.end(), m) == taken.end()) return m;
    }
  }
  return m;
}

// --- the mesh ---------------------------------------------------------------------------------

void make_mesh(const Setting& setting, u32 seed, u32 index, const Piece& piece, Mesh& mesh) {
  constexpr u32 k_none = 0xffffffffu;
  constexpr f64 k_tile_metres = 2.0;
  std::vector<Primitive> parts(k_part_count);
  std::vector<V3> points;
  std::vector<u32> written;
  for (u32 axis = 0; axis < 3; ++axis) {
    const u32 ua = (axis + 1) % 3;
    const u32 va = (axis + 2) % 3;
    const u32 nu = piece.cells[ua];
    const u32 nv = piece.cells[va];
    const u32 stride = nu + 1;
    const usize count = static_cast<usize>(stride) * (nv + 1);
    for (const bool positive : {false, true}) {
      points.resize(count);
      for (u32 b = 0; b <= nv; ++b)
        for (u32 a = 0; a <= nu; ++a) {
          u32 at[3] = {0, 0, 0};
          at[axis] = positive ? piece.cells[axis] : 0u;
          at[ua] = a;
          at[va] = b;
          points[static_cast<usize>(b) * stride + a] = surface_point(piece, at);
        }
      const f64 sign = positive ? 1.0 : -1.0;
      const V3 facing{axis == 0 ? sign : 0.0, axis == 1 ? sign : 0.0, axis == 2 ? sign : 0.0};
      const f64 step_u = piece.size[ua] / static_cast<f64>(nu) / k_tile_metres;
      const f64 step_v = piece.size[va] / static_cast<f64>(nv) / k_tile_metres;
      // A vertex a part a face: the normal is the face's own, one-sided at its edges, so parts
      // share a smooth border inside a face and an edge of the box is hard.
      written.assign(count * k_part_count, k_none);
      auto corner = [&](u32 part, u32 a, u32 b) {
        u32& slot = written[count * part + static_cast<usize>(b) * stride + a];
        if (slot != k_none) return slot;
        const usize row = static_cast<usize>(b) * stride;
        const V3 du = points[row + std::min(a + 1, nu)] - points[row + (a == 0 ? 0u : a - 1)];
        const V3 dv = points[static_cast<usize>(std::min(b + 1, nv)) * stride + a] -
                      points[static_cast<usize>(b == 0 ? 0u : b - 1) * stride + a];
        // An upright face's texture stands up: across it, then up it.
        const f64 fu = static_cast<f64>(a) * step_u;
        const f64 fv = static_cast<f64>(b) * step_v;
        slot = parts[part].vertex(points[row + a], cross(du, dv) * sign, axis == 2 ? fu : fv,
                                  axis == 2 ? fv : fu);
        return slot;
      };
      for (u32 b = 0; b < nv; ++b)
        for (u32 a = 0; a < nu; ++a) {
          const u32 part = face_part(piece, axis, positive, a, b);
          const u32 c0 = corner(part, a, b);
          const u32 c1 = corner(part, a + 1, b);
          const u32 c2 = corner(part, a + 1, b + 1);
          const u32 c3 = corner(part, a, b + 1);
          parts[part].quad(c0, c1, c2, c3, facing);
        }
    }
  }
  std::vector<u32> taken;
  for (u32 part = 0; part < k_part_count; ++part) {
    if (parts[part].indices.empty()) continue;
    parts[part].material = static_cast<u32>(mesh.materials.size());
    if (setting.library) {
      taken.push_back(library_material(seed, index, part, taken));
      mesh.materials.push_back(town_material(taken.back()));
    } else {
      mesh.materials.push_back(part_material(seed, index, part));
    }
    mesh.primitives.push_back(std::move(parts[part]));
  }
}

// A flat ground under every block, a quad every `pitch` metres, so it culls and refines as a mesh.
void make_ground(const Setting& setting, f64 width, f64 depth, Mesh& mesh) {
  Material m;
  if (setting.library) {
    m = town_material(first_material(k_cobble));
  } else {
    m.name = "ground";
    m.image = k_looks[k_paving_look].file;
    m.roughness = 0.95;
  }
  mesh.materials = {m};
  mesh.primitives.resize(1);
  Primitive& prim = mesh.primitives[0];
  // The town's covers half a square kilometre, and is not what the scene is loaded for.
  const f64 pitch = setting.library ? 8.0 : 4.0;
  const u32 nx = cells_along(width, pitch, 1);
  const u32 nz = cells_along(depth, pitch, 1);
  for (u32 j = 0; j <= nz; ++j)
    for (u32 i = 0; i <= nx; ++i) {
      const f64 x = (static_cast<f64>(i) / static_cast<f64>(nx) - 0.5) * width;
      const f64 z = (static_cast<f64>(j) / static_cast<f64>(nz) - 0.5) * depth;
      prim.vertex(V3{x, 0.0, z}, V3{0.0, 1.0, 0.0}, static_cast<f64>(i), static_cast<f64>(j));
    }
  for (u32 j = 0; j < nz; ++j)
    for (u32 i = 0; i < nx; ++i) {
      const u32 a = j * (nx + 1) + i;
      prim.quad(a, a + 1, a + nx + 2, a + nx + 1, V3{0.0, 1.0, 0.0});
    }
}

// --- the scene --------------------------------------------------------------------------------

// A block of buildings and the street on two sides of it, in metres.
struct Block {
  f64 width, depth, street;
};
// A hundred meshes of the ceiling's, each class in rows of its own.
constexpr Block k_ceiling_block{96.0, 48.0, 12.0};
struct ClassRows {
  u32 columns;
  f64 first, step;
};
constexpr ClassRows k_ceiling_rows[] = {
    {7, 7.0, 0.0}, {9, 17.0, 4.0}, {15, 26.0, 4.0}, {15, 35.0, 4.0}};
// Two rows of eight houses of the town's, back to back, a plot each; the small pieces stand in the
// street before them, and the landmarks in lots behind the last block.
constexpr f64 k_plot = 16.0;
constexpr u32 k_plots_across = 8;
constexpr Block k_town_block{8.0 * k_plot, 2.0 * k_plot, 8.0};
constexpr f64 k_lot = 40.0;
// The town's classes by their place in the setting's table.
constexpr u32 k_house = 0;
constexpr u32 k_landmark = 1;

struct Plan {
  Block block = k_ceiling_block;
  u32 columns = 1;
  u32 rows = 1;
  f64 width = 0.0;
  f64 depth = 0.0;
  u32 placed[k_most_classes] = {};  // instances of each class
  u32 lots_across = 1;              // the town's landmarks, and where their rows start
  f64 lots_front = 0.0;
};

// The blocks in a grid about as deep as it is wide: a block and its streets are about twice as wide
// as deep in the ceiling, and more than three times in the town.
Plan plan_of(const Setting& setting, u32 meshes) {
  Plan p;
  for (u32 i = 0; i < meshes; ++i) {
    const u32 kind = class_of(setting, place_of(setting, i));
    p.placed[kind] += setting.classes[kind].copies;
  }
  const bool town = setting.library;
  if (town) p.block = k_town_block;
  const u32 each = town ? 2u * k_plots_across : 100u;
  const u32 blocks = ((town ? p.placed[k_house] : meshes) + each - 1u) / each;
  const u32 wide = town ? 3u : 2u;
  while (wide * p.columns * p.columns < blocks)
    ++p.columns;
  p.rows = (blocks + p.columns - 1) / p.columns;
  p.width = static_cast<f64>(p.columns) * (p.block.width + p.block.street) + p.block.street;
  p.depth = static_cast<f64>(p.rows) * (p.block.depth + p.block.street) + p.block.street;
  if (town) {
    p.lots_front = p.depth;
    p.lots_across = static_cast<u32>(p.width / k_lot);
    p.depth += k_lot * static_cast<f64>((p.placed[k_landmark] + p.lots_across - 1) / p.lots_across);
  }
  return p;
}

JsonValue triple(f64 x, f64 y, f64 z) {
  JsonValue a = JsonValue::array();
  a.push_back(JsonValue(x));
  a.push_back(JsonValue(y));
  a.push_back(JsonValue(z));
  return a;
}

// Where a piece stands on the plan, from its corner, and how it is turned.
struct Spot {
  f64 x = 0.0;
  f64 z = 0.0;
  f64 yaw_deg = 0.0;
};

// A block's corner nearest the plan's.
Spot block_corner(const Plan& plan, u32 block) {
  const Block& b = plan.block;
  Spot s;
  s.x = static_cast<f64>(block % plan.columns) * (b.width + b.street) + b.street;
  s.z = static_cast<f64>(block / plan.columns) * (b.depth + b.street) + b.street;
  return s;
}

Spot ceiling_spot(const Setting& setting, const Plan& plan, u32 seed, u32 index) {
  const u32 place = place_of(setting, index);
  const u32 kind = class_of(setting, place);
  const ClassRows& rows = k_ceiling_rows[kind];
  const u32 slot = place - setting.classes[kind].first;
  Spot s = block_corner(plan, index / 100u);
  s.x += (static_cast<f64>(slot % rows.columns) + 0.5) * plan.block.width /
         static_cast<f64>(rows.columns);
  s.z += rows.first + static_cast<f64>(slot / rows.columns) * rows.step;
  // A bay is wider than its column is deep, so it is turned by halves; the rest by quarters.
  const u32 turn = hash3(index, k_draw_turn, seed) % 4u;
  s.yaw_deg = 90.0 * static_cast<f64>(setting.classes[kind].form == Form::Bay ? turn & 2u : turn);
  return s;
}

// The `at`-th instance of its class. Houses face the street they stand on.
Spot town_spot(const Plan& plan, u32 kind, u32 at, u32 turn) {
  if (kind == k_landmark) {
    Spot s;
    s.x = (static_cast<f64>(at % plan.lots_across) + 0.5) * k_lot;
    s.z = plan.lots_front + (static_cast<f64>(at / plan.lots_across) + 0.5) * k_lot;
    s.yaw_deg = 90.0 * static_cast<f64>(turn);
    return s;
  }
  // A small piece stands before house `at` of the houses, four to a plot's front and then a row
  // further out.
  const u32 houses = std::max(1u, plan.placed[k_house]);
  const u32 house = at % houses;
  const u32 each = 2u * k_plots_across;
  Spot s = block_corner(plan, house / each);
  const bool back = house % each >= k_plots_across;
  s.x += (static_cast<f64>(house % k_plots_across) + 0.5) * k_plot;
  if (kind == k_house) {
    s.z += back ? 1.5 * k_plot : 0.5 * k_plot;
    s.yaw_deg = back ? 0.0 : 180.0;
    return s;
  }
  const u32 slot = at / houses;
  const f64 out = 1.0 + 1.5 * static_cast<f64>(slot / 4u);
  s.x += 4.0 * (static_cast<f64>(slot % 4u) - 1.5);
  s.z += back ? 2.0 * k_plot + out : -out;
  s.yaw_deg = 90.0 * static_cast<f64>(turn & 2u);
  return s;
}

JsonValue place_piece(const Plan& plan, u32 index, const std::string& name, const Spot& spot) {
  JsonValue instance = JsonValue::object();
  instance.set("mesh", JsonValue(index + 1u));  // 0 is the ground
  instance.set("name", JsonValue(name));
  instance.set("translation", triple(spot.x - 0.5 * plan.width, 0.0, spot.z - 0.5 * plan.depth));
  instance.set("yaw_deg", JsonValue(spot.yaw_deg));
  return instance;
}

JsonValue camera_key(f64 time, JsonValue position, JsonValue target) {
  JsonValue key = JsonValue::object();
  key.set("time", JsonValue(time));
  key.set("position", std::move(position));
  key.set("target", std::move(target));
  return key;
}

// Twelve seconds: along the middle street at eye height, then up and back over the whole town.
JsonValue camera_path(const Plan& plan) {
  const f64 street = static_cast<f64>(plan.rows / 2u) * (plan.block.depth + plan.block.street) +
                     0.5 * plan.block.street - 0.5 * plan.depth;
  const f64 half = 0.5 * plan.width;
  JsonValue keys = JsonValue::array();
  keys.push_back(camera_key(0.0, triple(4.0 - half, 1.7, street), triple(0.0, 3.0, street)));
  keys.push_back(
      camera_key(6.0, triple(-0.25 * half, 1.7, street), triple(half, 3.0, street + 8.0)));
  keys.push_back(camera_key(12.0, triple(-half, 0.3 * half + 20.0, -0.5 * plan.depth - 20.0),
                            triple(0.0, 0.0, 0.0)));
  JsonValue path = JsonValue::object();
  path.set("format", JsonValue("engine.camera-path.v1"));
  path.set("name", JsonValue("static-town"));
  path.set("description",
           JsonValue("Twelve seconds: the middle street at eye height, then the whole town."));
  path.set("interpolation", JsonValue("Smooth"));
  path.set("fps", JsonValue(u64{60}));
  path.set("znear", JsonValue(0.1));
  path.set("keys", std::move(keys));
  return path;
}

// --- the command ------------------------------------------------------------------------------

bool write_text(const std::string& dir, const char* name, const JsonValue& value, u64* hash,
                std::string& error) {
  const std::string text = write_json(value) + "\n";
  if (hash != nullptr) *hash = hash_bytes(text.data(), text.size(), *hash);
  const std::string path = io::join_path(dir, name);
  if (io::write_file(path, text) == io::Status::Ok) return true;
  error = "cannot write " + path;
  return false;
}

std::string town_stem(u32 index) {
  char name[32];
  std::snprintf(name, sizeof(name), "town-%05u", index);
  return name;
}

std::string hex(u64 value) {
  char text[24];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
  return text;
}

bool whole_number(std::string_view text, u32& out) {
  const auto r = std::from_chars(text.data(), text.data() + text.size(), out);
  return r.ec == std::errc{} && r.ptr == text.data() + text.size();
}

int usage(const char* why) {
  std::fprintf(
      stderr,
      "engine-content town-kit: %s\n"
      "usage: engine-content town-kit <directory> [--setting ceiling|town] [--meshes <n>]\n"
      "                               [--seed <n>] [--picture-side <n>]\n"
      "  writes n distinct static meshes (.gltf + .bin), their PNGs, manifest.json for\n"
      "  build-all, and scene.json and camera-path.json placing them; kit.json says what\n"
      "  was made. ceiling, the default: %u meshes of two to five material parts, each\n"
      "  placed once. town: %u meshes, most of them houses of ten to fourteen parts, each\n"
      "  placed as often as a town has it. The pictures are %u texels a side; a power of\n"
      "  two from 16 to 4096 is taken\n",
      why, k_settings[0].meshes, k_settings[1].meshes, k_default_side);
  return k_exit_usage;
}

int fail(const std::string& error) {
  std::fprintf(stderr, "engine-content town-kit: %s\n", error.c_str());
  return k_exit_error;
}

// The record of the kit in `dir`, when that is the kit asked for and it is whole. A kit of
// thousands is hundreds of megabytes of writing, so a second call leaves it: kit.json deleted, it
// is remade.
bool standing_kit(const std::string& dir, const Setting& setting, u32 meshes, u32 seed, u32 side,
                  JsonValue& record) {
  std::string text;
  if (io::read_file(io::join_path(dir, "kit.json"), text) != io::Status::Ok) return false;
  if (!parse_json(text, record).ok) return false;
  auto holds = [&](const char* key, u32 wanted) {
    const JsonValue* value = record.find(key);
    u64 v = 0;
    return value != nullptr && value->get_u64(v) && v == wanted;
  };
  const JsonValue* complete = record.find("complete");
  const JsonValue* made_as = record.find("setting");
  bool whole = false;
  return complete != nullptr && complete->get_bool(whole) && whole && made_as != nullptr &&
         made_as->as_string() == setting.name && holds("version", k_town_kit_version) &&
         holds("meshes", meshes) && holds("seed", seed) && holds("picture_side", side);
}

// Writes the setting's pictures, `side` texels each way, and folds their pixels into `hash`.
bool write_pictures(const std::string& dir, const Setting& setting, u32 side, u64& hash,
                    std::string& error) {
  if (setting.library) return write_town_pictures(dir, side, hash, error);
  for (u32 i = 0; i < k_look_count; ++i) {
    Image image;
    draw_look(image, i, side);
    hash = hash_bytes(image.rgba.data(), image.rgba.size(), hash);
    if (!write_image(dir, k_looks[i].file, image, error)) return false;
  }
  return true;
}

// The pictures a kit's meshes name, each once.
struct Named {
  std::vector<std::string> pictures;

  void add(const std::string& name) {
    if (!name.empty() && std::find(pictures.begin(), pictures.end(), name) == pictures.end())
      pictures.push_back(name);
  }
  void add(const Mesh& mesh) {
    for (const Material& m : mesh.materials) {
      add(m.image);
      add(m.normal);
      add(m.surface);
    }
  }
};

int report(JsonValue& record, bool kept) {
  record.set("kept", JsonValue(kept));
  JsonWriteOptions line;
  line.pretty = false;
  std::printf("%s\n", write_json(record, line).c_str());
  return k_exit_ok;
}

}  // namespace

int town_kit_command(int argc, char** argv) {
  std::string dir;
  const Setting* setting = &k_settings[0];
  bool counted = false;
  u32 meshes = 0;
  u32 seed = k_default_seed;
  u32 side = k_default_side;
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--meshes" || a == "--seed" || a == "--picture-side") {
      if (i + 1 >= argc) return usage("an option is missing its value");
      u32& value = a == "--meshes" ? meshes : (a == "--seed" ? seed : side);
      if (!whole_number(argv[++i], value)) return usage("an option takes a whole number");
      counted = counted || a == "--meshes";
    } else if (a == "--setting") {
      if (i + 1 >= argc) return usage("an option is missing its value");
      const std::string_view name = argv[++i];
      setting = nullptr;
      for (const Setting& s : k_settings)
        if (name == s.name) setting = &s;
      if (setting == nullptr) return usage("--setting takes ceiling or town");
    } else if (!a.empty() && a[0] == '-') {
      return usage("unknown option");
    } else if (!dir.empty()) {
      return usage("town-kit takes one directory");
    } else {
      dir = std::string(a);
    }
  }
  if (dir.empty()) return usage("town-kit takes one directory");
  if (!counted) meshes = setting->meshes;
  if (meshes == 0) return usage("--meshes is at least 1");
  if (side < 16 || side > 4096 || (side & (side - 1)) != 0)
    return usage("--picture-side is a power of two from 16 to 4096");
  JsonValue standing;
  if (standing_kit(dir, *setting, meshes, seed, side, standing)) return report(standing, true);
  const std::string mesh_dir = io::join_path(dir, "meshes");
  if (io::make_directories(mesh_dir) != io::Status::Ok) return fail("cannot make " + mesh_dir);

  JsonValue record = JsonValue::object();
  record.set("format", JsonValue("engine.town-kit.v1"));
  record.set("version", JsonValue(k_town_kit_version));
  record.set("setting", JsonValue(setting->name));
  record.set("meshes", JsonValue(meshes));
  record.set("seed", JsonValue(seed));
  record.set("picture_side", JsonValue(side));
  record.set("complete", JsonValue(false));
  std::string error;
  if (!write_text(dir, "kit.json", record, nullptr, error)) return fail(error);

  u64 hash = k_hash_seed;
  if (!write_pictures(mesh_dir, *setting, side, hash, error)) return fail(error);

  const Plan plan = plan_of(*setting, meshes);
  Named named;
  JsonValue sources = JsonValue::array();
  JsonValue scene_meshes = JsonValue::array();
  JsonValue instances = JsonValue::array();
  auto name_mesh = [&](const std::string& stem) {
    const std::string path = "meshes/" + stem + ".gltf";
    JsonValue source = JsonValue::object();
    source.set("source", JsonValue(path));
    sources.push_back(std::move(source));
    JsonValue entry = JsonValue::object();
    entry.set("name", JsonValue(stem));
    entry.set("path", JsonValue(path));
    scene_meshes.push_back(std::move(entry));
  };
  {
    Mesh ground;
    make_ground(*setting, plan.width, plan.depth, ground);
    if (!write_mesh(mesh_dir, "ground", "town-kit", ground, error, &hash)) return fail(error);
    named.add(ground);
    name_mesh("ground");
    JsonValue instance = JsonValue::object();
    instance.set("mesh", JsonValue(u64{0}));
    instance.set("name", JsonValue("ground"));
    instance.set("translation", triple(0.0, 0.0, 0.0));
    instances.push_back(std::move(instance));
  }
  struct Tally {
    u64 meshes = 0;
    u64 triangles = 0;
    u32 fewest = 0xffffffffu;
    u32 most = 0;
    u32 fewest_parts = 0xffffffffu;
    u32 most_parts = 0;
  };
  Tally by_class[k_most_classes];
  u64 triangles = 0;
  u64 placed_triangles = 0;
  u64 parts = 0;
  for (u32 i = 0; i < meshes; ++i) {
    const Piece piece = make_piece(*setting, seed, i);
    Mesh mesh;
    make_mesh(*setting, seed, i, piece, mesh);
    const std::string stem = town_stem(i);
    if (!write_mesh(mesh_dir, stem, "town-kit", mesh, error, &hash)) return fail(error);
    named.add(mesh);
    name_mesh(stem);
    const u32 t = mesh.triangles();
    const u32 mesh_parts = static_cast<u32>(mesh.primitives.size());
    Tally& tally = by_class[piece.kind];
    ++tally.meshes;
    tally.triangles += t;
    tally.fewest = std::min(tally.fewest, t);
    tally.most = std::max(tally.most, t);
    tally.fewest_parts = std::min(tally.fewest_parts, mesh_parts);
    tally.most_parts = std::max(tally.most_parts, mesh_parts);
    triangles += t;
    placed_triangles += static_cast<u64>(t) * setting->classes[piece.kind].copies;
    parts += mesh_parts;
  }
  // The town's copies go round the meshes, so a neighbourhood holds as many different ones as it
  // has room for.
  u32 rounds = 0;
  for (u32 c = 0; c < setting->class_count; ++c)
    rounds = std::max(rounds, setting->classes[c].copies);
  u32 stood[k_most_classes] = {};
  for (u32 copy = 0; copy < rounds; ++copy)
    for (u32 i = 0; i < meshes; ++i) {
      const u32 kind = class_of(*setting, place_of(*setting, i));
      if (copy >= setting->classes[kind].copies) continue;
      if (setting->library) {
        const u32 turn = hash3(i, k_draw_turn + copy, seed) % 4u;
        instances.push_back(place_piece(plan, i, town_stem(i) + "-" + std::to_string(copy),
                                        town_spot(plan, kind, stood[kind]++, turn)));
      } else {
        instances.push_back(
            place_piece(plan, i, town_stem(i), ceiling_spot(*setting, plan, seed, i)));
      }
    }
  const u64 placed = instances.size() - 1;  // but for the ground

  JsonValue manifest = JsonValue::object();
  manifest.set("meshes", std::move(sources));
  JsonValue scene = JsonValue::object();
  scene.set("format", JsonValue("engine.scene.v1"));
  scene.set("name", JsonValue("static-town"));
  scene.set("camera_path", JsonValue("camera-path.json"));
  scene.set("description",
            JsonValue(setting->library
                          ? "Houses of many material parts, a few landmarks and small pieces, each "
                            "placed as often as a town has it, written by `engine-content town-kit "
                            "--setting town` (docs/experiments/static-town.md)."
                          : "Distinct static meshes, each placed once in blocks of a hundred, "
                            "written by `engine-content town-kit` "
                            "(docs/experiments/static-town.md)."));
  scene.set("meshes", std::move(scene_meshes));
  scene.set("instances", std::move(instances));
  if (!write_text(dir, "manifest.json", manifest, &hash, error) ||
      !write_text(dir, "scene.json", scene, &hash, error) ||
      !write_text(dir, "camera-path.json", camera_path(plan), &hash, error))
    return fail(error);

  JsonValue classes = JsonValue::object();
  for (u32 c = 0; c < setting->class_count; ++c) {
    if (by_class[c].meshes == 0) continue;
    JsonValue tally = JsonValue::object();
    tally.set("meshes", JsonValue(by_class[c].meshes));
    tally.set("triangles", JsonValue(by_class[c].triangles));
    tally.set("fewest", JsonValue(by_class[c].fewest));
    tally.set("most", JsonValue(by_class[c].most));
    tally.set("fewest_parts", JsonValue(by_class[c].fewest_parts));
    tally.set("most_parts", JsonValue(by_class[c].most_parts));
    tally.set("placed", JsonValue(plan.placed[c]));
    classes.set(setting->classes[c].name, std::move(tally));
  }
  record.set("triangles", JsonValue(triangles));
  record.set("parts", JsonValue(parts));
  record.set("placed", JsonValue(placed));
  record.set("placed_triangles", JsonValue(placed_triangles));
  record.set("pictures", JsonValue(setting->library ? town_picture_count() : k_look_count));
  record.set("pictures_named", JsonValue(static_cast<u64>(named.pictures.size())));
  record.set("classes", std::move(classes));
  record.set("hash", JsonValue(hex(hash)));
  record.set("complete", JsonValue(true));
  if (!write_text(dir, "kit.json", record, nullptr, error)) return fail(error);
  return report(record, false);
}

}  // namespace engine::content
