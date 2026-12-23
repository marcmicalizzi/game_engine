# E22: a cushion with no core under a plate for sixty seconds

- **Question ([10 §10.5](../plan/10-roadmap-risks.md#105-experiments-to-run-before-committing)):** does a volume under a sustained rigid load creep, oscillate or penetrate, and may a resting volume sleep? E19's fixture answered early for twenty seconds on a cube with a rigid core through it ([E19](e19-lattice-cage.md#sustained-load-e22s-shape-early-data)); a core holds a soft body up from inside, and a cushion has none.
- **Date:** 2026-12-23 (roadmap S80). **Machine:** a four-core cloud container, Linux 6.18, shared with other builds; `linux-gcc-release` (GCC 13, x86-64-v3), Jolt 5.6. **Not run:** `msvc-release`, the project's machine, a quiet machine. Every figure but the cost is the simulation's own and is the same on any machine (the end heights below are the same bits in `linux-clang-debug`); the cost is this machine's and is read only as a ratio of one part of a run to another.
- **Result:** up and down, the answer is the early data's: the plate comes to rest inside a second, 0.26 mm down at 1× and 1.03 mm at 5×, with no ring after it, nothing through the ground or the plate, and volume within 0.2% and 0.5% of rest. **Sideways it does not rest.** Under a plate held on a vertical guide the cushion walks out from under it, 0.2 mm/s at first and faster as it goes: 25 mm in sixty seconds at 1× and the plate on the ground at 222 s; 398 mm at 5×, with 42 of its 243 particles still under the plate at the sixtieth second. With the plate left free the plate walks off the cushion instead. A cushion with no plate on it stays where it is.
- **The sleep question:** by the backend's own test both runs would have been allowed to sleep half a second after the plate was let go, and by then the plate was within 5 µm of where it would be a minute later (1×). So a loaded cushion is at rest **vertically** as early as the test can say so. But what the test would have put to sleep was a cushion that was moving, slowly, in a direction nothing was pushing it: a sleep there stops a walk the solver should not be making, and this row does not take that as "may sleep". **Status: Measured.** The walk's cause is roadmap S168, and the sleep decision waits on it.

## The fixture

`domain/physics/bench/e22_cushion.h`, run for sixty seconds by `physics.e22.cushion` (`bench/e22_bench.cpp`) and for two by `tests/e22_cushion_tests.cpp`. It measures and changes nothing: the solver, every default and the sleep setting are as they were, and the cushion is created with sleeping off so that what a sleep would have cut short is there to read.

```
build/linux-gcc-release/domain/physics/engine_physics_bench --filter=physics.e22.cushion --repeats=1 --warmup=0 --quiet
```

prints, a row, one `#` line for the fixture, a `{"case":"second"}` line a simulated second and a `{"case":"sustained"}` line for the run. The row's argument is the run (`sub_steps × 1000000 + free × 100000 + load × 1000 + seconds`): `1060` and `5060` are the two the plan asks for, and `60` (no plate), `105060` (the plate off its guide), `1005060` (one sub-step) and `1600` (1× for ten minutes) are the controls this page needed once the cushion walked.

**The cushion** is 0.40 × 0.10 × 0.40 m: 9 × 3 × 9 = 243 particles on a cubic cell of 5 cm, 2,066 edges and 768 tetrahedra, nothing attached and nothing held, lying on a static ground plane. It is the module's own lattice, cut: `build_lattice_volume` makes a cube, so a cube nine a side is built and its three lowest layers kept with every edge and tetrahedron wholly inside them, and only the top face is made by the fixture (the test holds the cut's volume to 0.016 m³ both from the tetrahedra and from the closed surface).

| What | Value | From |
|---|---|---|
| Plan, 0.40 × 0.40 m | E19's fixture's side | the tree's own fixture, so the footprint under the load is one already measured on |
| Thickness, 0.10 m | a quarter of the side | **no source.** It stands for a seat cushion; the publishers' and reference hosts could not be read from this machine, so no seat or mattress dimension is cited and the figure is owed (S168) |
| Particles, 243 | one solve group | [ADR-0029](../adr/0029-deformable-volume-budgets.md)'s default cage, at most 256 |
| Iterations 8, sub-steps 2 | `k_cage_iterations_default`, `k_cage_sub_steps_default` | ADR-0029 |
| Edge compliance, 1.0e-4 m/N | 1 / (E·h) at `k_default_stiffness_pa` = 200 kPa and h = 5 cm | plan 07 §7.10's stiffness; E19's hand-set 1e-4 is the same formula's 175 kPa at its 5.71 cm cell |
| Volume compliance, 2.81e-9 | `volume_compliance_for(0.8, 0.05)` | plan 07 §7.10's preservation of 0.8 |
| Strain limit 0.5 | enforced | plan 07 §7.10, ADR-0029 decision 4 |
| Density 1000 kg/m³, so 16 kg | plan 07 §7.10 | flesh's density and not a foam's; the loads are multiples of it, as the row asks |
| Friction 0.6, particle radius 0.33 of a cell (16.5 mm) | E19's fixture's two contact numbers | |

Two cells through the thickness is what the default cage buys a slab this shape. It can say how far the slab's faces close; it cannot say anything about how strain is spread through the thickness.

**The plate** is a rigid box 0.50 × 0.10 × 0.50 m, so it covers the top face with 5 cm to spare all round, of 16 kg and of 80 kg. **How it is set down:** the cushion settles for two seconds under its own weight (its top sags 0.09 mm); the plate is then made touching, its underside one particle radius above the highest particle, which is where the backend's contact holds a surface, with no velocity, and let go. The whole weight comes on at once and from no height. Two gentler hands were tried first and both were wrong in this backend, which the header's comment keeps: an upward impulse once a tick against a share of gravity makes the plate *rise* 0.7 mm a tick, because the step applies gravity a sub-step at a time; and putting the plate's velocity back to zero each tick takes away the impulse the cushion holds it up with, so at one sub-step the plate sank through the cushion in three seconds.

**The guide.** A free plate leans and walks (below, and roadmap S77 reports the same of E19's cage), so the plate is on a vertical guide: before each step its sideways position, its rotation and every velocity but the vertical are put back to zero. It is the harness's guide and acts once a step; inside a step the plate is a free body. The most it took out in any one step was 0.014 mm at 1× and 0.14 mm at 5×.

**What is read each tick:** the plate's underside; the lowest and the highest particle centre; of the particles under the plate's footprint, how far the highest centre is above the underside and how many centres are inside the plate's box; the tetrahedra's summed volume against rest and how many have turned inside out; the largest particle displacement over the tick divided by the tick (E19's "surface speed"); the largest of the backend's own particle velocities; the cushion's centroid in the plane and its turn about the vertical; and the wall clock inside `World::step` alone. Creep is the least-squares slope of the plate's height over the last half of the run; "settled" is two seconds after the plate is let go, as E19's row waits two after its drop.

## Up and down: it rests

| | 1× (16 kg) | 5× (80 kg) | no plate |
|---|---|---|---|
| Plate when let go | 132.910 mm | 132.910 mm | (the cushion's own top, 132.910) |
| Plate at 2 s | 132.654 mm | 131.880 mm | 132.910 |
| Sunk at 2 s | **0.256 mm** | **1.030 mm** | 0 |
| The plate's swing in the first second | 0.37 mm | 1.08 mm | 0.0001 |
| The plate's swing in each second from the second on | 0.0003 to 0.0007 mm | 0.0001 to 0.0003 mm, to the tenth second | 0.0001 |
| Plate at 10 s | 132.654 | 131.879 | 132.910 |
| Plate at 60 s | 132.658 | 126.672 (the cushion is leaving, below) | 132.910 |
| Creep, 2 s to 60 s | −0.004 mm (a rise) | 5.21 mm | 0 |
| Creep slope, last half | +0.00015 mm/s | −0.134 mm/s | 0 |
| Lowest particle centre, any tick | 16.5 mm, the radius | 16.5 mm | 16.5 mm |
| Ticks with a centre under the ground plane | **0** | **0** | 0 |
| Ticks with a centre inside the plate | **0** | **0** | |
| Deepest a particle's sphere overlapped the plate | 0.17 mm | 2.9 mm, while leaving; 0.07 mm in the first ten seconds | |
| Volume against rest, at 2 s | 0.9982 | 0.9950 | 0.9996 |
| Volume, lowest at any tick | 0.9972 | 0.9918 | 0.9996 |
| Tetrahedra inside out, any tick | 0 | 0 | 0 |

At 1× the plate's height at the sixtieth second is 4 µm from its height at the second, and its swing about the fitted line over the last thirty seconds is 0.002 mm. There is no ring: the swing is over inside the first second. At 5× the same holds for ten seconds (131.880 at the second, 131.879 at the tenth), and everything after that is the cushion leaving: 13 µm down by the twentieth second with every particle still under the plate, and 5.2 mm by the sixtieth with 42 left.

The depths say the slab is stiffer than its authored Young's modulus: 16 kg and 80 kg on 0.16 m² are 0.98 and 4.9 kPa, and 0.256 and 1.030 mm of a 100 mm slab are strains of 0.26% and 1.03%, which is 380 and 480 kPa against 200 kPa authored (and a bulk modulus of 267 kPa at a preservation of 0.8). A slab four times as wide as it is thick, gripped by friction on both faces, is expected stiffer than a free column; how much stiffer this lattice should be was not derived, so the two figures are recorded and not judged.

**So, for the plan's cell:** no creep, no oscillation and no penetration in the direction of the load, at either load, for as long as the cushion is under the plate; and nothing here asks for a different damping or volume-preservation default.

## Sideways: it walks

| Second | 1×: centroid from where it was built | 1×: surface speed | 5×: centroid | 5×: surface speed | 5×: particles under the plate | no plate: centroid |
|---|---|---|---|---|---|---|
| 1 | 0.22 mm | 0.21 mm/s | 0.59 mm | 0.59 mm/s | 243 | 0.005 mm |
| 2 | 0.43 | 0.22 | 1.19 | 0.64 | 243 | 0.005 |
| 5 | 1.10 | 0.23 | 3.37 | 0.85 | 243 | 0.007 |
| 10 | 2.32 | 0.26 | 8.73 | 1.35 | 243 | 0.010 |
| 20 | 5.20 | 0.33 | 31.2 | 3.50 | 243 | 0.017 |
| 30 | 8.79 | 0.41 | 79.4 | 6.26 | 216 | 0.024 |
| 40 | 13.3 | 0.51 | 152 | 8.85 | 189 | 0.029 |
| 50 | 18.8 | 0.61 | 257 | 14.3 | 120 | 0.034 |
| 60 | **25.1** | **0.71** | **398** | 11.8 | 42 | **0.039** |

The surface speed never falls toward zero as E19's did (0.008 mm/s at twenty seconds): it is the walk, it is there from the first second, and it grows. The ten-minute row at 1× carries it to its end: the first particle is out from under the plate at the ninetieth second, and at the 222nd the plate is on the ground with the cushion beside it.

| Row | What walked | How far in 60 s | Where it ends |
|---|---|---|---|
| `1060`, 1×, guided | the cushion | 25.1 mm, toward (−4.9, −24.6) mm in x and z | still wholly under the plate |
| `5060`, 5×, guided | the cushion | 398 mm, toward (−134, −375) | 42 particles under the plate |
| `60`, no plate | nothing | 0.04 mm | at rest: 0.006 mm/s |
| `105060`, 5×, free plate | the plate | 110 mm; the cushion 0.35 mm | the plate still on, 189 particles under it |
| `1005060`, 5×, guided, one sub-step | the cushion | 495 mm, toward (−148, −472) | the plate on the ground at the 46th second |
| `1600`, 1×, guided, 600 s | the cushion | 590 mm by the end | the plate on the ground at the 222nd second |

What these rows say, and no more than that:

- **It needs the plate.** Alone, the cushion drifts 0.04 mm in a minute. Under a plate of its own mass it drifts six hundred times that.
- **It is not the guide.** Off the guide, the plate does the walking and the cushion stays. The guide decides which of the two moves.
- **It grows with the load and with the step.** About three times faster at 5× than at 1× in the first seconds, and about two and a half times as fast again at one sub-step as at two.
- **It has a direction.** Every guided row goes toward −z, with a fifth to a third as much −x. The fixture is square and the load is central, so nothing in the scene names that direction; z is the lattice's outer index, and each cell's tetrahedra are cut along one diagonal.

What it is **not** is the material giving way: volume holds, nothing is inside out, and the plate's height does not move until the cushion is part way out. And it is not friction being too low in any physical sense: 0.6 on both faces under a vertical load is a cushion that stays.

The cause was not found, and this page does not guess at one as a finding. The candidates a next row can switch off one at a time on this bench: the soft body's contact friction against a dynamic body; the lean the plate takes inside a step; the order the backend visits particles and constraints in; the one diagonal the lattice's cells are cut along.

## Would it sleep

Nothing in the module names a rest criterion: `World::init` leaves the backend's settings as they come, so the criterion is the backend's, `mPointVelocitySleepThreshold` 0.03 m/s for `mTimeBeforeSleep` 0.5 s. **For a soft body the backend does not apply that number as its comment states it**: its update compares the largest particle's *squared* speed with the threshold unsquared, so the bar is 0.03 m²/s², a speed of 173 mm/s. The bench therefore reads the question three ways, each needing the plate under 0.03 m/s as well, since the two are one island:

| Reading | 1× | 5× | 5×, one sub-step | no plate |
|---|---|---|---|---|
| **Coded**: the backend as written, particle velocities squared under 0.03 | 0.50 s | 0.58 s | 1.07 s | 0.50 s |
| **Stated**: the same velocities under 0.03 m/s | never in 60 s | never | 46.4 s (the plate was down) | 0.50 s |
| **Observed**: displacement over a tick under 0.03 m/s | 0.50 s | 0.58 s | 0.95 s | 0.50 s |
| Farthest a particle went after the coded second | **25.4 mm** | **405 mm** | 505 mm | 0.10 mm |
| Farthest the plate went after it | **0.004 mm** | 5.21 mm | 131 mm | 0.0001 mm |
| Moved more than 1 mm after it | yes, sideways only | yes | yes | no |

Seconds are from the tick the plate is let go, and 0.50 is the soonest the test can answer at all. The distance "moved" is judged against is 1 mm, 1% of the thickness.

Two things here were not known before the run.

**A particle resting under a dynamic body does not read as still.** The backend's own velocity for the fastest particle is 82 mm/s for as long as the plate rests on the cushion at two sub-steps, and 160 mm/s at one, while the same particle's displacement over the tick is 0.2 mm/s. Those are 9.81 m/s² × 1/120 s and × 1/60 s to within 4%, a sub-step's worth of gravity; the cushion alone reads 0.04 to 0.06 mm/s. So the threshold **as stated** would never let a loaded cushion sleep, and the threshold **as coded** lets it sleep with room at two sub-steps (0.082² is 22% of 0.03) and with little at one (0.160² is 85%). A resting cushion's sleep under a load rests on that squared comparison, which reads like a slip in the backend and not a decision.

**The coded test answers at the first moment it can.** The plate's first-second swing is 0.4 to 1.1 mm with the fastest particle at 112 and 151 mm/s, under the bar of 173, so the half second is all, or nearly all, that is waited.

**The answer.** Vertically, a loaded cushion may sleep half a second after the load is on it: nothing it does afterwards in the direction of the load is as much as 5 µm at 1×, or 1 µm in the ten seconds before it starts to leave at 5×. But the body that would be put to sleep is walking, and sleeping it would be what stops the walk. That makes sleep a mask over a fault, where the plan asked whether a body that has *come to rest* may stop being solved. This row's answer is therefore: **not on this evidence; find the walk first** (S168). If the walk turns out to be the plate's and not the cushion's, the half second stands.

## Cost a tick

The plan's question about cost is whether it is **flat** over a long rest, and that is all that is read here: this is a shared four-core cloud machine, and the absolute figure (about 0.8 ms a tick for 243 particles at sixteen position solves, on the calling thread, no pool) is an upper bound for this machine and says nothing about the project's. The wall clock is taken round `World::step` alone, as a median over the first ten seconds and over the last ten. The whole bench was run twice, one after the other, with the machine's one build lock held so that no other build ran beside it; the load average went 3.0, 2.0, 1.5 across the two runs (other rows' test runs were not stopped).

| Row | First 10 s, µs a tick | Last 10 s | Last / first | The same, second run |
|---|---|---|---|---|
| 1×, 60 s | 791.5 | 793.8 | **1.003** | 800.7, 789.4, **0.986** |
| 5×, 60 s | 798.7 | 754.5 | **0.945** | 788.0, 771.0, **0.978** |
| no plate, 60 s | 751.8 | 756.8 | 1.007 | 742.6, 790.9, 1.065 |
| 5×, free plate | 803.2 | 785.9 | 0.978 | 882.6, 799.9, 0.906 |
| 5×, one sub-step | 469.8 | 427.0 | 0.909 | 401.5, 386.8, 0.964 |
| 1×, 600 s | 855.5 | 751.9 | 0.879 | 808.0, 761.7, 0.943 |

**Flat, to what this machine can tell.** At 1× the last ten seconds cost what the first ten did to within 1.5% in both runs. The control, where nothing changes at all between the first second and the last, moves by +0.7% and +6.5% between its own two runs, so about 7% is this machine's noise, and the two rows the plan asks for are inside it. The rows that fall by more are the two whose scene changes (at one sub-step and over ten minutes the plate ends on the ground with the cushion beside it, and a cushion carrying nothing has fewer contacts to resolve) and the free plate's second run, whose first window was 10% dearer than the same window a minute and a half earlier. No row rises but the control's second run. The world's own deformable figure (`soft_body_budget`, in the JSON as `budget_first_ms` and `budget_last_ms`) tracks the wall clock to 2%. One sub-step costs 0.51 to 0.59 of two, which is the module's rule that cost is linear in solves, plus what does not halve.

Nothing accumulates: there is no term in a tick's cost that grows with how long the cushion has been resting.

## What the row leaves

- **The walk's cause and its mend**, then this bench again, then the sleep decision: roadmap S168.
- **The thickness is unsourced** (above), and the density is flesh's. A read seat or mattress dimension and a foam's density would make the fixture stand for the thing it is named after; neither changes the walk, which E19's cube shows too (S77).
- **`msvc-release` and the project's machine were not run.** The heights should be the same bits there; nobody has looked.
- **The backend's squared comparison** is written down here and in the [physics page](../subsystems/physics.md#whether-a-soft-body-sleeps); whether it is reported upstream, pinned by a test, or left is S168's to decide with the sleep it governs.
- **The guide acts once a step.** A plate that cannot lean at all (the backend can lock a body's rotation; the module does not expose it) would say whether the lean inside a step is the walk's seed.
