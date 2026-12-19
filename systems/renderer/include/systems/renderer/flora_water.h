#pragma once

// **Plants under water move with it** (roadmap W182; docs/subsystems/flora.md, "Motion under
// water"; the grounding is docs/experiments/plants-under-water.md). Where a part of a swaying tree
// stands in water, the water's velocity bends it as the wind does where it is dry: the same motion
// contract (`flora_part_poses`), the same compliance, the same streamlining law and the same caps,
// with the load read from the water's dynamic pressure instead of the air's.
//
// **What a frame needs, and who gives it.** The renderer may not ask the water capability (it is
// optional and the renderer is not), so the host hands it a question (`FrameFlora::water`, a
// function pointer and its context): the water at a point, as `FloraWaterPoint` says. A host with a
// water query answers it from the state where one runs and from the bodies and channels where none
// does: wet or dry, the level, the depth and the current. **The waves are the drawn ones**: where
// a tree stands in a body whose shore train the GPU scene draws, its swell is that train as the
// picture has it at the tree's place (`FloraDrawnTrain`): its height there, shoaled by linear
// theory and broken at 0.78 of the depth (McCowan, the water's own breaker index), the way it
// travels there and its phase from the arrival field the surface's crests stand by, so a branch
// and the crest beside it move together. The near-bed motion under it is the closed form of linear
// wave theory (`flora_wave_orbit`). **Asked once a tree**: none of this moves until a live state
// does (W182's part 3), so a tree is asked when it is placed and kept; a frame asks only for the
// trees added since the last. No question, or `renderer.flora.water` false (the default), and
// nothing here runs: every pose is the bytes it was.
//
// **The load.** Drag is in proportion to the fluid's density times the speed squared (and past a
// mean day's load, the speed to the species' streamlining exponent: `flora_storm_load`), so a
// water speed U bends a part as a wind of U times the square root of the density ratio does. The
// compliance table is a lean at a 5 m/s mean day of wind, so a water speed's strength is U over
// `k_flora_water_ref_m_s`, 5 m/s times sqrt(1.2 / 1000): 0.173 m/s of water is a mean day's
// wind, 0.5 m/s a gale's, 1 m/s a storm's. The angle is then held as the wind's is: by the load the
// frame's padding was written for (`FloraWind::max_load`), so a submerged part never leaves its
// instance's spheres, and short of turning past the water's direction (`flora_bend_cap`).
//
// **The wet share.** A part is wet over the stretch of its rest axis below the surface; a load
// spread along its length bends it by its moment about the pivot, and the moment of the wet
// stretch [s0, s1] (fractions of the length) is s1^2 - s0^2 of the whole. A part's rotation is the
// water's times that share plus the wind's times the rest: a rising stem wet to a quarter of its
// height takes a sixteenth of the water's turn, a willow's curtain hanging into a stream to half
// its length three quarters. A share of zero leaves the wind's rotation untouched, to the bit.
//
// **The waves' to-and-fro** (Luhar & Nepf 2016, J. Fluids Struct. 61): a blade whose length is
// small against the water's orbital excursion (L = l / A_w << 1) is pushed over early in each half
// cycle and held there until the flow reverses, so its bend follows the velocity; one long against
// it (L >> 1) stands nearly upright and its tip goes to and fro with the water's excursion, so its
// bend follows the displacement, a quarter period later, and is no larger than the excursion over
// its length. The engine blends the two phases by L^2 / (1 + L^2) (its choice: the source gives
// the limits, not a blend) and holds the wave's share of the angle to atan(A_w / l) at every L.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <systems/renderer/flora_motion.h>

#include <span>

namespace engine::gfx {
struct WaterSurface;
}

namespace engine::renderer {

// 5 m/s (the mean day the compliance table is a lean at) times sqrt(rho_air / rho_water), with
// air at 1.2 kg/m^3 and fresh water at 1,000: the water speed whose drag is a mean day's wind's.
// Sea water's 1,025 moves it by 1.2 %, inside what the compliance table was set to; one number
// serves both.
inline constexpr f32 k_flora_water_ref_m_s = 0.17320508f;
inline constexpr f64 k_flora_gravity_m_s2 = 9.80665;

// What the host's water says at a point, in the world's frame: whether it is wet, the surface's
// height, the depth to the bed, the current in the ground plane (x, z), and any waves the host
// names there (a height, a period and `wave_to` where they travel to: zero, no wave). The GPU
// scene puts its drawn train in the wave's fields (`wave_drawn`, the arrival in seconds) where a
// tree stands in a body that draws one, over whatever the host named. Dry
// is an answer: `wet` false and the rest ignored.
struct FloraWaterPoint {
  bool wet = false;
  f64 level = 0.0;
  f32 depth = 0.0f;
  Vec2 current{};
  f32 wave_height_m = 0.0f;
  f32 wave_period_s = 0.0f;
  Vec2 wave_to{};
  bool wave_drawn = false;    // the wave is a drawn train's: its phase is its arrival's
  f32 wave_arrival_s = 0.0f;  // the drawn train's arrival at the point, on the water's clock
};

// **A body's drawn train, kept for the trees** (`GpuScene`, at the load that builds its height
// function): the body's instance, its depth map's grid, the train's offshore height and its
// period on the water's clock, its deep-water direction, and four floats a texel of the field the
// GPU draws from (`gfx::WaterSurface`; water_swash.h, `k_water_field_channels`): the signed depth,
// the train's arrival, and the flux's `incident` and `kept` shares. 16 bytes a texel, kept only
// when `renderer.flora.water` is on at the load (turned on later, the trees feel no swell until
// the next load).
struct FloraDrawnTrain {
  u32 instance = 0;
  Vec2 origin{};  // body-local (x, z) of texel (0, 0)'s centre
  f32 texel_m = 0.0f;
  u32 size = 0;
  f32 height_m = 0.0f;
  f32 period_s = 0.0f;
  Vec2 direction{1.0f, 0.0f};
  Vector<f32> texels;
};
// The train of a body whose height function `surface` and `field` are (the GPU scene's, in hand
// at the load); `out.size` 0 when the body draws none.
void flora_drawn_train(u32 instance, const gfx::WaterSurface& surface, std::span<const f32> field,
                       FloraDrawnTrain& out);
// The train at a body-local point (x, z): its height there (shoaled, broken at 0.78 d, times the
// field's `incident` and `kept`), its period, the way it travels (the arrival's gradient; the
// deep-water direction where that is flat) and its arrival, into `out`'s wave fields. False, and
// `out` untouched, off the grid, on the bank or where the train has no height.
bool flora_drawn_wave(const FloraDrawnTrain& train, Vec2 local, FloraWaterPoint& out) noexcept;

// `renderer.flora.water`, read once a frame: false, the default, asks the host nothing and poses
// every tree as before W182.
bool flora_water_tunable() noexcept;

// **The wave's near-bed motion** (linear wave theory; the page has the source): the wavenumber k
// that solves omega^2 = g k tanh(k h) for omega = 2 pi / T over the depth h, and the horizontal
// orbital velocity's amplitude at the bed, u = omega (H / 2) / sinh(k h), with its excursion
// u / omega. A depth, a height or a period that is not positive answers zero everywhere.
struct FloraWaveOrbit {
  f64 k = 0.0;           // rad/m
  f64 omega = 0.0;       // rad/s
  f32 velocity = 0.0f;   // m/s, the amplitude at the bed
  f32 excursion = 0.0f;  // m, velocity / omega
};
FloraWaveOrbit flora_wave_orbit(f32 height_m, f32 period_s, f32 depth_m) noexcept;

// One instance's water in its mesh frame, filled once a frame by `flora_water_at` and read by
// `flora_part_poses` for every part.
struct FloraWaterAt {
  bool wet = false;
  // The world's height of a mesh-space point over the instance's origin is dot(up_row, p): the
  // second row of the instance's 3x4, so a tilted or scaled instance's parts are wet where the
  // world says.
  Vec3 up_row{0.0f, 1.0f, 0.0f};
  f32 level = 0.0f;           // the surface over the instance's origin, metres
  f32 metres = 1.0f;          // metres a mesh unit (the instance's scale)
  Vec3 current{};             // mesh frame, unit direction times the speed in m/s
  Vec3 wave_to{};             // mesh frame, unit; zero for no wave
  f32 wave_velocity = 0.0f;   // m/s at the bed
  f32 wave_excursion = 0.0f;  // m
  f64 wave_omega = 0.0;       // rad/s
  f64 wave_phase = 0.0;       // radians: -k times the origin's distance along wave_to, reduced
  bool wave_drawn = false;    // the wave is a body's drawn train's
};

// The wet share of a part: the moment share of its rest axis below the surface (above).
f32 flora_wet_share(const FloraWaterAt& water, Vec3 pivot, Vec3 direction,
                    f32 part_length) noexcept;

// The water's rotation vector for one part at `time_s`, before the wet share: the velocity the
// drag reads (the current plus the wave's to-and-fro in its blended phase), its load by
// `streamline` and `hold`, held at `max_load`, times `compliance`, the wave's share held to the
// excursion's angle, and the whole held by `flora_bend_cap` at the water's direction. Zero for no
// speed. `part_length` is the part's, mesh units.
Vec3 flora_water_turn(const FloraWaterAt& water, Vec3 direction, f32 part_length, f32 compliance,
                      f32 streamline, f32 hold, f32 max_load, f64 time_s) noexcept;

// One instance's `FloraWaterAt` from the host's answer at its origin: `rows` the instance's 3x4
// rows (mesh to world, translation in w), `inverse` its 3x3 inverted (world to mesh, rows),
// `origin` its foot in the world. A drawn wave's phase is its arrival's, -omega times it; a wave a
// host names, -k times the foot's distance along its way, which holds only over a level bed.
void flora_water_at(const FloraWaterPoint& point, const Vec4 (&rows)[3], const Vec3 (&inverse)[3],
                    WorldPos origin, FloraWaterAt& out) noexcept;

}  // namespace engine::renderer
