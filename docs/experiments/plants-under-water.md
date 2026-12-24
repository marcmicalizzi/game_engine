# Plants under water (W182)

Roadmap W182 (2026-12-16): a part of a swaying plant that stands in water is bent by the water's
current and its waves, as it is by the wind where it is dry. This page holds the sources read
before the design, the numbers taken from them, what the engine chose where they give only limits,
and what is left. The rules that follow are on [flora](../subsystems/flora.md#motion-under-water);
the code is `systems/renderer/flora_water.h`. Nothing here is measured yet: written 2026-12-16
without a compiler; compiled and its cases passing since 2026-12-18; its cost not yet flown.

## Sources, and how far each was read

| Source | Read | What it gives here |
|---|---|---|
| Luhar, M. and Nepf, H. M. (2016), Wave-induced dynamics of flexible blades, *Journal of Fluids and Structures* 61, 20–41 (arXiv 1510.01237, its HTML rendering) | the definitions, the scaling section, the eelgrass table and the observed blade motion | the Cauchy number Ca = ρ b U_w² l³ / (EI), the length ratio L = l / A_w, KC = U_w T_w / b; in waves le / l ~ Ca^(−1/3) for L ≪ 1 and ~ (Ca L)^(−1/4) for L ≫ 1, the fitted le / l = 0.70 (Ca L)^(−0.21); a blade short against the excursion is pushed over early in each half cycle and held until the flow reverses, one long against it stays nearly upright with a bend of order 1 / L and a tip that goes about as far as the water (a 20 cm blade at Ca = 36 moved its tip 1.3 times the excursion; at Ca = 1,200 the upper 70 % moved passively with the flow); eelgrass (*Zostera marina*) blades of 700–900 kg/m³, E 0.4–2.4 GPa, 15–200 cm long, under wave velocities of 5–100 cm/s at periods of 1–8 s |
| Luhar, M. and Nepf, H. M. (2011), Flow-induced reconfiguration of buoyant and flexible aquatic vegetation, *Limnology and Oceanography* 56 | **not read**: its repository page refused the fetch; known here only as the 2016 paper cites it | le / l ~ Ca^(−1/3) in a steady current at Ca ≫ 1 and Ca ≫ B, as the 2016 paper quotes it; no figure of it is used as if read |
| Linear (Airy) wave theory: Ellingsen and Brevik (2014), arXiv 1311.1073, §§2 and 3 with no shear; Douglass and Krolak (2008), *Highways in the Coastal Environment*, HEC-25, 2nd edition, FHWA-NHI-07-096, chapter 4; NOAA's teaching text "Lesson 9: Waves" for λ / 20 (all read 2026-12-23; no licence line in the first, none seen in the other two, both federal) | the dispersion relation (eq. 31), the orbital velocity (*derived* from the potential, eqs. 16 and 19), the deep limit; **HEC-25 differs on the shallow one**, λ / 25 for λ / 20: both are conventions | ω² = g k tanh(k h); the horizontal velocity σ a cosh k(z + h) / sinh(k h) cos θ and its excursion, its time integral; deep water past h > λ / 2, shallow under h < λ / 20; valid for small height over depth and over wavelength |
| Sand-Jensen (2003) on the drag of freshwater macrophytes, and the review of a plant in flow by Gosselin (2019) | **not read** (the review's PDF was not readable as text and nothing of it was kept) | nothing |

## What the engine takes, and why

**The load is the water's dynamic pressure on the plant the compliance table already describes.**
Drag is ½ ρ C_d A U² below reconfiguration, so for the same plant the ratio of a water speed's
load to a wind speed's is (ρ_water / ρ_air) (U_water / U_air)². The compliance table is a lean at
a 5 m/s mean day of wind (flora.md, "Stiffness, per species"), so a water speed's strength is
U / 0.1732 m/s: 5 m/s times sqrt(1.2 / 1,000) (`k_flora_water_ref_m_s`). Sea water's 1,025 kg/m³
moves the reference by 1.2 %, well inside what the table's eye-set numbers carry; one constant
serves fresh and salt water. A 0.17 m/s stream bends a submerged twig as a mean day does its
crown, 0.5 m/s as a gale, 1 m/s as a storm, which is why a weed bed in a brisk stream lies
streamed: the bend cap (`flora_bend_cap`, the elastica's limit the storm already uses) is what
holds a part short of turning past the flow.

**Past a mean day the load follows the species' own streamlining law** (`flora_storm_load` with
`FloraMesh::streamline`): drag on a reconfiguring body grows as U^(2+E). For a flexible blade at
large Cauchy number the 2016 paper's le / l ~ Ca^(−1/3) gives drag ~ ρ b le U² ~ U^(4/3) (this
page's derivation from its balance, not a figure the paper states), the same 4/3 the engine's
field kind takes from Alben et al. for a blade in air. A tree's or a shrub's part takes its crown's
exponent, 1.1 or 1.32; no aquatic crown was measured for it.

**Buoyancy is not taken.** The 2016 paper's B = (ρ − ρ_v) g b d l³ / (EI) stands an eelgrass blade
up in still water; the plants the engine poses today are land plants standing in water, whose
wood is near water's density, and no species of the catalogue is a submerged plant (the
wetland's sedges, rushes, reeds, cattails and arrowheads are emergent and of the field kind).
Their rest pose is upright already.

**The wet share.** A load spread along a part's length bends it by its moment about the pivot; the
moment of a uniform load on the stretch [s0, s1] of a part of unit length is (s1² − s0²) / 2, so the
wet stretch's share of the whole is s1² − s0² (`flora_wet_share`). A part's rotation is the water's
times that share plus the wind's times the rest, so a part crossing the surface is continuous in
the level and a dry part is the wind's to the bit. A uniform load is the engine's choice: the
velocity profile over the depth and the part's width along its length are not modelled.

**The waves.** The wave a tree feels is the train its body draws (`FloraDrawnTrain`, read at the
tree's foot from the field the GPU scene builds at the load): H is the train's offshore height
shoaled by linear theory's coefficient to the depth there and **held at 0.78 of the depth**,
McCowan's (1894) breaker index, the one the water's own train breaks by (water.md, "The mesh
moves", which cites it; the 1894 paper read 2026-12-24 as [the shore mechanics' sources](shore-mechanics.md#sources) say), times what refraction and breaking upwind
left of it (the field's `incident` and `kept`); T is the train's period on the water's clock; its
way is the arrival field's gradient and its phase −ω times the arrival, so a crest the picture
draws over a tree is the crest the tree feels, and two trees the crest reaches together swing
together whatever their depths (a phase of −k x with k at each tree's own depth would scramble
neighbours over hundreds of metres). Without the breaking hold the shallow limit (H / 2) √(g / h)
grows without bound: a 0.9 m, 10 s swell over 0.3 m gives 2.6 m/s where a broken one gives 0.67
(`flora_wave_orbit` holds any wave there). The near-bed
orbital velocity is ω (H / 2) / sinh(k h), its excursion that over ω, with k from the dispersion
relation by Newton's method in double (`flora_wave_orbit`). The velocity is taken **at the bed**
for every part of the plant: for a plant short against the depth that is its own; for a tall one
it is low by cosh(k z) / 1 at its tip's height z over the bed, the engine's simplification, stated.
The source gives two limits and no blend: a part short against the excursion (L ≪ 1) follows the
velocity, one long against it (L ≫ 1) the displacement, a quarter period later. The engine blends
the two phases by L² / (1 + L²) and holds the wave's share of the angle to atan(A_w / l) at every
L, the long blade's tip going as far as the water does; at L ≪ 1 that hold is near 90 degrees and
the drag's angle and the bend cap rule. The drag that bends a part is the flow across it, so the
angle goes as the cross-flow share (the sine of the angle between the flow and the part's axis):
nothing along the axis and no step as a wave swings the flow past it.

**What a part's angle may reach.** The water's angle is the compliance times the load held at the
frame's padding load (`FloraWind::max_load`), exactly as the wind's is, so a submerged part never
leaves the spheres its instance is culled by. That hold is chosen by the **wind's** ceiling today
(the padding ladder, renderer.md, "What a storm costs"): in a calm a 0.37 m/s stream, whose load
by the broadleaf law is (0.37 / 0.173)^1.1 = 2.3, is held at the calm rung's 2. The ladder does
not yet climb for the water.

## What it costs, to be measured

**One question a tree, once.** Nothing the answer holds moves until the water has a live state,
so a tree is asked when it is placed and its answer kept: a body's outline tests (and, for an
open body past its map, a terrain sample), a channel's index cell, the drawn trains' texels, and
the wave's Newton steps (twelve `tanh` in double). On the forest staging, 4,358 swaying trees,
that is 4,358 questions in the first frame with the tunable on and none in a steady frame after
it, by count; a streamed tile's trees are asked as it lands. A frame with water then costs the
poser one blend a wet part (the poser's own cost there is in
[the forest's CPU](forest-cpu-2026-10-21.md)). The kept trains are 16 bytes a texel of each
body's depth map that draws one, built only when the tunable is on at the load. The questions are on the frame's thread before the poser's pool,
inside the span the flora statistics time, so engine-view's report counts them in
`flora.pose_ms_mean`, and its `flora.water` block says how many were asked (the trees, the wet,
those under a drawn train, the questions, the most in one frame), so a flight that asked nothing
cannot pass for a cheap one. Measured on `content/test-scenes/willow-shallows` (twelve willows
across a shore under a swell) and on the forest staging, both with the tunable off and on, at
native resolution with no upscaler, the machine's state quoted. Off, nothing is asked and nothing
runs.

## Not built

- The field kind's blades in water (the sedges and reeds at a bank, a future submerged species):
  they are posed on the GPU from one load a frame and know no water; they need a per-instance
  water word beside the record (`gfx::InstanceDesc` does not grow) and the pool pass's blade law
  to read it.
- The waving of a submerged canopy by the shear layer over it (the aquatic canopy's own flutter),
  and the current's turbulence: a submerged part in a steady stream leans and does not flutter.
- Buoyancy, and a plant's own submerged species with its blade's properties from the table above.
- The water's demand on the padding ladder.
- Water that moves during a session: a live state's flow and level, a swell set by hand or a
  sky's track changing the train (the kept field is the load's), a tide.
- A tree whose foot is dry and whose limbs hang over water (a bank's willow): only the foot is
  asked, so its limbs stay the wind's.
- engine-host's answer: its `render.*` sessions name no water question, so they draw every tree
  dry.
- The velocity's profile over the depth: a channel's speed is its surface speed, used for every
  part, the bed's included.
