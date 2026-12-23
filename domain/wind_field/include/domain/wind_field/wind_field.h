#pragma once

// **The wind field's reference** (roadmap W210, W214; docs/subsystems/wind_field.md; the sources
// are docs/experiments/wind-among-obstacles.md and the design
// docs/experiments/wind-field-proposal.md; ADR-0082, proposed). On the CPU, in double: the closed
// forms the grounding read (a block's cavity and displacement, a street canyon's regime, a
// windbreak's lee, a canopy's profile, a ridge's crest, the terrain's maximum upwind slope), and
// the field round a set of boxes for one wind direction — Röckle's zones as URock writes them, made
// mass-consistent by the variational adjustment on a staggered grid — whose response at a place is
// what a later stage stores per direction sector and every reader samples. It owns no scene, no
// tile and no reader: nothing consumes it yet; the build at load, the sampler and the first
// readers are row W215, the content build's cached step W216.
//
// Scaffolded by tools/new-capability.ps1 (ADR-0027). ENGINE_WITH_WIND_FIELD=OFF and
// ENGINE_MINIMAL=ON remove it; nothing outside domain/wind_field names it.
//
//   [x] schema types      none yet: it holds no visible state (W215 adds the scene's opt-in)
//   [x] scheduler entry   none: the field is derived data built off the tick (k_phase is "none")
//   [x] render passes     none
//   [x] derived data      a tile's key (W216: `k_tile_version` below); the renderer keeps the tiles
//   [x] protocol methods  none
//   [x] tunables          none: a build's options are its desc, part of its key
//   [x] LOD policy        two levels, a coarse terrain layer and fine bricks (the design page)
//   [x] determinism       k_determinism below
//   [x] zero cost unused  nothing links it; a scene with no field has no view (the design page)
//   [x] docs, tests, size table
//   [x] bench             bench/wind_field_bench.cpp

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <string>

namespace engine::wind_field {

/// Not a tick system: a builder of derived data, run where the content build or a worker runs it.
inline constexpr const char* k_phase = "none";
/// "derived": the field is presentation for the trees, the water and the ears, a function of the
/// scene's geometry and the build's options alone, and never read back into a hashed tick. **The
/// same bytes on every toolchain** (W215): the build's turns come from the sector table below, its
/// box yaws, powers and logarithms from core/math's deterministic ports, and a golden of an encoded
/// slice taken on MSVC is reproduced by GCC and Clang (docs/subsystems/wind_field.md).
inline constexpr const char* k_determinism = "derived";
/// **The version of a built tile's bytes** (W216; docs/subsystems/wind_field.md, "A built tile kept
/// and read back"), part of the key a tile is kept under. **A change that moves any byte of any
/// tile adds one here and a line below**, in the same commit: a zone's form, a modulus, the solve
/// or its tolerance, an apron or a margin, the layers' height, the encoding, the blending heights.
/// A golden of this module that moves says one is due (the tile's own is in
/// tests/tile_builder_tests.cpp, "a built tile's bytes are the version's"); one that holds proves
/// nothing of the tiles it does not build. A new input of the build is not a version: it goes in
/// the build desc and in `tile_key` (src/tile_builder.cpp).
///  1 (2026-12-23): the first, the tiles as W215 to W298 build them.
inline constexpr u32 k_tile_version = 1;
/// The direction sectors a response is stored for (the terrain rose's sixteen; the design page).
inline constexpr u32 k_sectors = 16;
/// Where sector `s` blows to, a unit vector in the ground plane (x, z): s * 22.5 degrees from +x
/// towards +z, from a table of the nearest doubles, so a build's turn is the same bits everywhere.
struct SectorTo {
  f64 x = 1.0;
  f64 z = 0.0;
};
SectorTo sector_to(u32 sector) noexcept;

// ---- closed forms ------------------------------------------------------------------------------

/// The cavity's length behind a block (Fackrell 1984 as URock writes it): width `w` across the
/// wind, length `l` along it, height `h`, metres. 1.452 h for a cube.
f64 cavity_length(f64 w, f64 l, f64 h) noexcept;
/// The upwind displacement zone's length ahead of a face (URock: 1.5 w / (1 + 0.8 w / h)).
f64 displacement_length(f64 w, f64 h) noexcept;

/// Oke's three regimes for a wind across a long street of height `h` and width `street_w`.
enum class CanyonRegime : u8 { isolated_roughness, wake_interference, skimming };
CanyonRegime canyon_regime(f64 h, f64 street_w) noexcept;
inline constexpr f64 k_wake_interference_hw = 0.3;  // H/W at which wake interference begins
inline constexpr f64 k_skimming_hw = 0.7;           // and skimming

/// The wind `x_over_h` belt heights downwind of a windbreak of optical `density` in [0, 1], as a
/// share of the open wind: the extension service's table (deciduous 0.30, conifer 0.50, multi-row
/// 0.70, a solid fence 1.0, at the classes' middles), linear between rows and distances, 1 past
/// 30 heights and for a density under 0.2.
f64 windbreak_share(f64 x_over_h, f64 density) noexcept;

/// The mean wind at `z_over_h` of a canopy's height inside it, over the wind at its top: Cionco's
/// exp(a (z / h - 1)); 1 at and above the top.
f64 canopy_share(f64 z_over_h, f64 attenuation) noexcept;

/// Taylor and Lee's fractional speed-up at a crest: 2 h / L for a two-dimensional ridge, 1.6 h / L
/// for an axisymmetric hill, `half_length` the distance from the crest to half its height. Their
/// guidelines hold to a slope of 0.3; past it the crest is less and the lee separates.
f64 ridge_speed_up(f64 height, f64 half_length, bool two_dimensional) noexcept;

/// A heightfield, row-major `heights[k * nx + i]`, cells `cell_m` square.
struct Heights {
  const f64* heights = nullptr;
  u32 nx = 0;
  u32 nz = 0;
  f64 cell_m = 1.0;
};
/// Winstral's maximum upwind slope at cell (i, k) for a wind blowing to (to_x, to_z): the largest
/// tangent from the cell up to the ground at any cell centre upwind within `search_m` (marched at
/// a cell a step). Positive is sheltered, negative exposed; 0 on flat ground.
f64 max_upwind_slope(const Heights& ground, u32 i, u32 k, f64 to_x, f64 to_z,
                     f64 search_m) noexcept;

// ---- the field round boxes ---------------------------------------------------------------------

/// A building's footprint and height, in the world's ground plane (x, z), metres: its centre, its
/// half extents along its own axes, its height, and its own x axis in the world (a unit vector:
/// cos and sin of its yaw from +x towards +z). An axis rather than an angle, so that a box taken
/// from an instance's rotation needs no arctangent, whose last bit the C library decides.
struct Box {
  f64 x = 0.0;
  f64 z = 0.0;
  f64 half_x = 1.0;
  f64 half_z = 1.0;
  f64 height = 1.0;
  f64 axis_x = 1.0;
  f64 axis_z = 0.0;
};

/// One build: a grid aligned with the wind, `x` downwind, `y` up, `z` across; its origin is the
/// world point `origin_x`, `origin_z` and its cells `cell_m` across and `cell_y_m` high. The wind
/// blows to `sector_to(sector)` with the log profile of roughness `z0_m`, 1 at `ref_m`.
struct BlockDesc {
  const Box* boxes = nullptr;
  u32 box_count = 0;
  u32 nx = 32;
  u32 ny = 16;
  u32 nz = 32;
  f64 cell_m = 2.0;
  f64 cell_y_m = 2.0;
  f64 origin_x = 0.0;
  f64 origin_z = 0.0;
  u32 sector = 0;  // [0, k_sectors): where the wind blows to, sector_to's
  f64 z0_m = 0.1;
  f64 ref_m = 10.0;
  /// The mass-consistent step: Gauss's precision moduli, the largest divergence it leaves (|div|
  /// times a cell over the reference wind) and an iteration ceiling. URock's moduli are 1 and 1;
  /// with them the step sends a block's blocked wind through a passage beside it (24 % over the
  /// free field's where Blocken et al. find at most 8 %), so the vertical one is 3, which lets
  /// it go over the roofs instead (5 %) and keeps a cube's reattachment near the LES spread.
  /// **A modulus tuned on two cases** (the cube and the passage, the calibration set), not a
  /// source's number, and partly the passage's domain's doing (docs/subsystems/wind_field.md,
  /// "The moduli"); one held-out case is checked against it.
  f64 alpha_h = 1.0;
  f64 alpha_v = 3.0;
  f64 tolerance = 1.0e-4;
  u32 max_iterations = 4000;
  /// The solve's over-relaxation (W293; wind_field.md, "The solve"): 0, the default, is Young's
  /// optimum for the vertical line relaxation on this grid with no box, which is what every build
  /// uses; a value inside (0, 2) is taken as given, for the cases that measure the sweeps against
  /// ω.
  f64 sor_omega = 0.0;
  /// **The solve by multigrid** (W298; wind_field.md, "The solve by multigrid"): false, the
  /// default, is the line relaxation above, to the bit what it was; true solves the same system to
  /// the same tolerance by V-cycles whose smoother is a red-black column relaxation at ω 1
  /// (`sor_omega` is not read), so the field differs from the line solve's by what the tolerance
  /// allows.
  /// `max_iterations` then bounds the sweeps of the build's own grid.
  bool multigrid = false;
  bool solve = true;  // false keeps the zones' field, for the cases that compare the two
  /// **The zones binned** (W271; wind_field.md, "What a place's zones look at"): each cell's zones
  /// visit only the boxes whose zones' rectangle in the wind's frame (`k_zone_bin_cells` cells a
  /// bin) holds it, in the boxes' own order, so the field is the same bits as a visit of every
  /// box and a sector costs its cells times the handful of boxes near each. False visits every
  /// box at every cell, for the case that holds the two to the bit.
  bool bin = true;
  /// **A stop** (W271; wind_field.md, "What a load waits for"): null, or a function called with
  /// `stop_context` before each relaxation sweep; when it answers true the build gives up, false
  /// and "the build was stopped", `iterations` the sweeps done. The tile builder passes the
  /// renderer's flag, so a scene's release waits for one sweep and not for a solve of hours. A
  /// multigrid solve asks before each smoothing of each level: two sweeps and one other pass.
  bool (*stop)(const void* context) = nullptr;
  const void* stop_context = nullptr;
};

/// The side of a zone bin, in the grid's cells (`BlockDesc::bin`).
inline constexpr u32 k_zone_bin_cells = 8;

/// **Where a box's zones reach for one sector** (W271; wind_field.md, "A field over a city"): in
/// the wind's frame about the world's origin (`along` downwind, `across` to its left: the world
/// point's dot with `sector_to(sector)` and with its quarter turn), the box's upwind and lee faces,
/// and the band across the wind its zones stand in, computed exactly as the build's zones are
/// (URock's displacement ahead of the upwind face, the cavity and the wake of `k_wake_length`
/// cavities behind the lee face, all within the zones' width). Outside [`up - displacement`,
/// `lee + k_wake_length * cavity`] by [`across_min`, `across_max`] the box's zones are nothing.
struct Reach {
  f64 up = 0.0;
  f64 lee = 0.0;
  f64 across_min = 0.0;  // the zones' band: the footprint's band across the wind, by its share
  f64 across_max = 0.0;
  f64 foot_min = 0.0;  // the footprint's own band across the wind (its bounding box)
  f64 foot_max = 0.0;
  f64 displacement = 0.0;
  f64 cavity = 0.0;
  f64 reach_up() const noexcept { return up - displacement; }
  f64 reach_down() const noexcept;
};
Reach box_reach(const Box& b, u32 sector) noexcept;

/// The field: face velocities on a staggered grid (`u` on the x faces, `v` on the y faces, `w` on
/// the z faces, each over the reference wind), the solid cells, and what the solve did.
struct BlockField {
  u32 nx = 0;
  u32 ny = 0;
  u32 nz = 0;
  f64 cell_m = 0.0;
  f64 cell_y_m = 0.0;
  f64 z0_m = 0.1;
  f64 ref_m = 10.0;
  Vector<f64> u;           // (nx + 1) * ny * nz, index (k * ny + j) * (nx + 1) + i
  Vector<f64> v;           // nx * (ny + 1) * nz, index (k * (ny + 1) + j) * nx + i
  Vector<f64> w;           // nx * ny * (nz + 1), index (k * ny + j) * nx + i, k to nz
  Vector<f64> turbulence;  // a cell's gust factor over the free wind's, nx * ny * nz
  Vector<u8> solid;        // nx * ny * nz, index (k * ny + j) * nx + i
  // The sweeps of this grid, whichever solve ran; a multigrid's whole cycles beside them (0 for the
  // line solve), the cells relaxed over every level (a cycle's two other passes a level, the
  // residual's and the correction's, are not in it), and the last cycle's own factor, its largest
  // residual over the one before (W298).
  u32 iterations = 0;
  u32 cycles = 0;
  u64 cell_sweeps = 0;
  f64 cycle_factor = 0.0;
  f64 omega = 0.0;  // the over-relaxation the solve used (fitted unless the desc named one)
  f64 divergence_before = 0.0;  // the zones' field's largest |div| cell / U_ref
  f64 divergence_after = 0.0;
  // What the zones looked at: the places evaluated (faces and centres) and the boxes they visited,
  // so `zone_visits / zone_places` is a place's comparisons (W271).
  u64 zone_places = 0;
  u64 zone_visits = 0;
  // The seconds before the solve: the solid cells, the bins and the zones (W277: what a city
  // tile's sector spends outside its sweeps). A clock's reading, never part of the field's bytes.
  f64 zone_seconds = 0.0;
};

/// The free wind of the build's profile at height `y_m` over its value at `ref_m`.
f64 free_profile(const BlockField& field, f64 y_m) noexcept;

/// Builds the field for one direction. A null or empty box list is the open field (the log
/// profile, nothing solid). False, `field` empty and the reason in `error`, for a desc the build
/// refuses: no cells or a cell not over zero, a roughness `z0_m` not over zero, a reference
/// height not over the roughness (the profile's normalisation would divide by zero), a grid whose
/// arrays pass the index type (2^32 entries), moduli not over zero, or an over-relaxation neither 0
/// (fitted) nor inside (0, 2), or a sector past the sixteen. The desc is validated, never asserted:
/// W215 feeds it a scene's data.
/// Also false for a stop asked ("the build was stopped") and for a multigrid whose residual was not
/// a finite number, or was larger at the ceiling on its sweeps than when it was first read ("the
/// multigrid solve diverged"): `field` then holds no answer.
bool build_block_field(const BlockDesc& desc, BlockField& field, std::string* error = nullptr);

/// The bytes a build of this grid holds at its peak, counted from its arrays: the field's own and
/// the solve's (W298; wind_field.md, "What a multigrid holds"). The boxes' bins and a multigrid's
/// tables for each axis, kilobytes, are not counted. The grid is one `build_block_field` accepts.
u64 build_bytes(u32 nx, u32 ny, u32 nz, bool by_multigrid) noexcept;

/// The largest |div u| of the field, times a cell over the reference wind.
f64 max_divergence(const BlockField& field) noexcept;

/// The response at cell (i, j, k): the mean wind's components along, across and up over the free
/// wind at the cell's height, and the gusts' factor. Zero in a solid cell.
struct Response {
  f64 along = 1.0;
  f64 across = 0.0;
  f64 up = 0.0;
  f64 turbulence = 1.0;
};
Response response_at(const BlockField& field, u32 i, u32 j, u32 k) noexcept;

/// The flow through the plane x = (face index) `i`, cells [k0, k1) by [0, j1), over the free
/// wind's through the same section: a passage's flow rate against the free field's.
f64 flow_ratio(const BlockField& field, u32 i, u32 k0, u32 k1, u32 j1) noexcept;

/// The four bytes a cell and a sector keep (the design page): along, across and up in steps of
/// 1/32 over -4 to +3.97 (the foot of a tall tower over the free wind at 2 m can pass 2), the
/// turbulence factor in steps of 1/64 to 3.98.
struct Encoded {
  i8 along = 0;
  i8 across = 0;
  i8 up = 0;
  u8 turbulence = 0;
};
inline constexpr f64 k_response_steps = 32.0;    // steps a unit of along, across and up
inline constexpr f64 k_turbulence_steps = 64.0;  // steps a unit of the turbulence factor
/// Encodes a response; `clamped`, when given, is set when any of the four left its range.
Encoded encode(const Response& r, bool* clamped = nullptr) noexcept;
Response decode(Encoded e) noexcept;
/// The layer `j` of a build encoded cell by cell, `out[k * nx + i]`; returns the number of cells
/// whose response the encoding clamped, which a build that stores the layer reports, never hides.
u32 encode_layer(const BlockField& field, u32 j, Vector<Encoded>& out);

/// True once the tile's builder (src/tile_builder.cpp) is in gfx's registry as "field": what a case
/// asks to know the whole-archive link kept the registrar.
bool tile_builder_registered() noexcept;

/// The zones' choices that are the engine's, not a source's (docs/subsystems/wind_field.md).
inline constexpr f64 k_cavity_turbulence = 1.5;  // a cavity's gusts over the free wind's
inline constexpr f64 k_wake_length = 3.0;        // the wake, in cavity lengths (URock)

}  // namespace engine::wind_field
