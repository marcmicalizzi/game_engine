# water_state (domain)

**Purpose.** The shallow-water equations as a finite-volume step on a regular grid, on the CPU, in
`double`: the reference every later form of the engine's simulated water is held to (roadmap W173,
stage 1, W184). A rectangle of square cells carries depth and the two momenta, the ground's store and
a few carried quantities; a step moves them over a bed the caller hands in at every step, with
wetting and drying, bed friction, sources, the ground's take and the carried quantities' sources,
decay and exchange with the bed, and gives out per cell the speed, the stress at the bed and the
rate of dissipation. It draws nothing, holds no world position, and is not the shipped path: the
card's `float` step (W175) and whatever is cut down from it for the frame are checked against these
cases within stated bounds. The grounding is [water-state-grounding](../experiments/water-state-grounding.md);
the decision that the engine's water carries a state is W173's, recorded in an ADR of its own.

**Why this shape.** The full equations are the only set the grounding page read that holds a pool's
backwater, a bore and a drying front together and keeps a lake at rest
([§7](../experiments/water-state-grounding.md#7-a-reading-for-the-design-kept-apart-from-the-sources));
the kinematic and local inertial waves cannot pool or cannot drain, the diffusion wave's explicit
step collapses on flat water. Among the full equations' schemes the hydrostatic reconstruction
(Audusse et al.) was taken over the central-upwind scheme with Bollermann et al.'s wet/dry
reconstruction because at first order it is a few lines over any flux of the system without a bed,
keeps the depth non-negative under the ordinary step limit with no draining-time bookkeeping, and
puts the bed only into a face's reconstruction, so a bed that changes between steps needs nothing
recomputed. It is first order in space and time: W184 takes first order through every case first,
and second order only after. `double` because the reference is the answer, not the budget: the
round-off it leaves is the floor a `float` step is measured against, and its footprint is stated,
not minimised. **What first order costs is measured below** — the dam breaks' and the bowl's errors,
and a head lost at a bed step under moving water ("The hollow") that the next form of the scheme has
to remove.

**What it can be trusted for, and what not.** Trusted: conservation of water and of every carried
quantity to the rounding of the sums; a depth that never goes negative; a lake at rest, exactly, over
any bed; dam breaks and bores at first order, with the energy a bore loses; the ground's take by
Green and Ampt; the same bytes at any thread count and on MSVC, GCC and Clang. **Not trusted: any
steady flow over a bed that steps between neighbouring cells by a fraction of the depth or more** —
a dam's lip, a weir, a ledge in a stream, terrain sampled coarser than its relief under thin water.
There the level upstream stands too high by about q Δz / (h √(g h)) (q the discharge per width, Δz
the step, h the depth beside it), and refining the cells does not help ("The hollow").

**Owned data.** The state of one rectangle: depth, momenta, the ground's store and the carried
quantities, and the ledger of what entered and left it. The bed, its roughness, the sources, the
soil's parameters and the carried quantities' sources and exchange are the caller's and are read,
never kept.

**Public API.** `include/domain/water_state/water_state.h`: `Config` (with a `CarriedConfig` per
quantity), `Inputs`, `Ledger` (with a `CarriedLedger` per quantity), `Solver`;
`include/domain/water_state/fall_link.h`: `FallLink`, `FallLinkLedger`, `Foot` and
`add_foot_sources`, `SleepingEnd`, and the fall's closed forms ("A fall as a link").

**Depends on.** `base`, `containers`, `math` (the deterministic `exp` and `log`), `jobs`.

## The state's layout

Structure of arrays, one `double` per cell in each, cell (x, y) at index `y * nx + x`, x east, y
north, cells `cell_m` square:

| array | what | unit |
|---|---|---|
| `depth()` | h | m |
| `momentum_x()`, `momentum_y()` | hu, hv | m²/s |
| `ground()` | water the ground's store holds, as a depth | m |
| `carried(k)`, k < `Config::carried` ≤ 4 | amount of quantity k per area; its concentration is `carried(k) / h` | unit · m |

The outputs of the last step, the same layout: `speed()` (m/s), `bed_stress_x()`/`bed_stress_y()`
(Pa, the friction law's), `dissipation()` (W/m², "The dissipation"). The scratch the step needs —
the velocities, the per-row maxima and sums, and for every x face (`nx + 1` a row) and y face (`ny +
1` rows of `nx`) its mass flux, its normal momentum's flux twice (one per side), its transverse
momentum's flux, its energy's flux and each carried quantity's flux — is the solver's, allocated once
at construction; a step allocates nothing, with or without a job system (the rows are dealt in at most
64 chunks, which `jobs::parallel_for` holds without allocating; `rows_per_job` is raised to make it so).

**Each face's flux is computed once and stored**, and both cells beside it take it from the store,
one subtracting and the other adding the same number. That is what makes the water (and each
carried quantity) conserved to the last rounding of the sums, never to a flux computed twice that
could differ in its last bit.

**Footprint** (*stated, not minimised*): the state is 32 + 8k bytes a cell, the outputs 32, the
velocities 16 and the faces 2 × (40 + 8k), about **160 + 24k bytes a cell**, 208 with two carried
quantities; a quantity fed at fronts only adds 16 (a speed a face, W193). A `float` step keeps what it keeps; this one is not its model for memory.

## The step

```cpp
water_state::Solver solver(config);            // allocates everything
solver.depth()[i] = ...;                       // the initial state, written in place
water_state::Inputs in;                        // spans of nx * ny doubles; all but bed_m may be empty
in.bed_m = bed;  in.manning = n;  in.source_m_per_s = s;
in.ground_effective_conductivity_m_per_s = k;  // about half a soil's saturated figure
in.ground_suction_m = psi_deficit;  in.ground_capacity_m = cap;
in.carried_source[0] = ...;  in.carried_exchange[1] = ...;
f64 dt = solver.step(in, max_dt, jobs);        // one step of min(stable, max_dt) s; 0 if the inputs do not fit
u64 n  = solver.advance(in, duration_s, jobs); // to exactly duration_s, the last step shortened
```

`jobs` may be null (one thread); with a `jobs::JobSystem` the rows are dealt out
`Config::rows_per_job` at a time, which does not change a byte. Each step, in this order:

1. **Velocities and the step's length.** u = hu/h and v = hv/h, and zero where h is under
   `dry_depth_m` (Bollermann, Chen, Kurganov and Noelle 2014, section 2: ε = 10⁻⁹). The step is
   Δt = min(`max_dt`, C Δx / (max(|u| + c) + max(|v| + c))), c = √(g h), C = `cfl` = 0.45.
2. **The faces.** At a face between cells L and R (or a cell and its ghost), the hydrostatic
   reconstruction (Audusse, Bouchut, Bristeau and Sainte-Marie 2016, (3.3)–(3.5)): the face's bed
   z* = max(z_L, z_R), each side's depth h*_L = max(0, h_L + z_L − z*), h*_R = max(0, h_R + z_R − z*),
   and each side's state (h*, h* u, h* v) with its own cell's velocities. Between the two states the
   flux of the system without a bed, the central-upwind flux of Bollermann et al. (2.8),
   H = (a⁺ F(U⁻) − a⁻ F(U⁺)) / (a⁺ − a⁻) + a⁺ a⁻ / (a⁺ − a⁻) (U⁺ − U⁻), with the one-sided speeds
   a⁺ = max(u⁺ + √(g h⁺), u⁻ + √(g h⁻), 0) and a⁻ = min(u⁺ − √(g h⁺), u⁻ − √(g h⁻), 0) of (2.13)–(2.14),
   applied to the transverse momentum and to the energy as further components. x faces use u as the
   normal velocity, y faces v. Two identical states give the exact flux of that state (what the
   formula equals in exact arithmetic), which is what keeps a lake at rest at rest to the bit. A
   carried quantity's flux is the mass flux times the concentration of the cell it comes from.
3. **The update.** The hydrostatic reconstruction's update (Audusse et al. 2016, (3.1)–(3.2)):
   U' = U − Δt/Δx (F_{i+1/2−} − F_{i−1/2+}) in each direction, where the normal momentum's flux on each
   side is H plus g/2 (h_i² − h*²) for that side's h*. The g/2 h_i² of the two faces of one cell cancel
   exactly, so each face stores H − g/2 h*_L² and H − g/2 h*_R² and the cell takes the difference; the
   bed enters here and, where it falls under the higher cell's water, in the film's push on that water
   (W260, [the push](../experiments/steep-slope-form.md#the-push): this engine's derivation, not a published mend; W269),
   its fall capped at one cell's width, a face of 45° ([ADR-0086](../adr/0086-the-film-push-on-a-falling-bed-capped-at-a-cell.md),
   [the cap](../experiments/steep-slope-form.md#the-cap-at-one-cells-width)): past it the bed is a riser, which
   pushes only the lower cell's water, and a lake at rest over it stays exact (in floating point whenever the
   computed h_L − h_H is at least the capped fall, which past the cap holds by a margin of Δz − Δx).
   The cap is `Config::push_cap_cells` cells' width (W309): 1, ADR-0086's, by default, and the drop's
   cases also run tan 30° and none (infinity), the variants [the drop](../experiments/vertical-drop-cap.md)
   compares. The card's step reads the default alone; its mirror is a later step.
4. **The dissipation** of the transport, below.
5. **Clamp and sources.** A depth a rounding error below zero is set to zero and the water that
   added is counted (`Ledger::roundoff_m3`). Then the source: h += Δt s for s ≥ 0, and for s < 0 the
   lesser of Δt |s| and what the cell holds, counted in `Ledger::source_m3`.
6. **The ground's take**, below.
7. **Friction.** Manning's law as the grounding page writes it,
   **τ**_b/ρ = g n² |**u**| **u** / h^(1/3) ([§1](../experiments/water-state-grounding.md#the-shallow-water-equations)),
   taken implicitly in its coefficient (*derived* here: a linearly implicit Euler step of
   d(h**u**)/dt = −g n² |**u**| (h**u**) / h^(4/3) with |**u**| held at its value after the update):
   (h**u**)' = (h**u**)* / (1 + Δt g n² |**u***| / h^(4/3)). It can stop a flow and never reverse
   one, at any Δt. h^(1/3) is `det::exp(det::log(h) / 3)`.
   So a settled sheet's speed lags: u (u + Δt g S) = u_M² ([what is left](../experiments/steep-slope-form.md#what-is-left)).
   **`Config::friction_full_implicit`** (W264, off by default) takes |**u**| at the step's end: with
   s = Δt g n² |**u***| / h^(4/3) the one positive root is (h**u**)' = (h**u**)* / ((1 + √(1 + 4s)) / 2)
   (*derived*; the direction kept), so drive and friction balance exactly at any Δt. The default is
   already the exact integral of the friction alone at a fixed depth; the lag is the split's, and
   the switch trades that exactness (a stiff decay keeps about 1/√s where the exact keeps 1/s) for
   the settled balance. It stops a flow
   and never reverses one, and needs only `sqrt` (`hashed` holds). Xia and Liang (2018, *Adv. Water
   Resour.* 117, 87–97) solve a fully implicit friction in closed form in an explicit scheme (CC BY;
   **abstract read**, text refused to the fetch); the formula is derived here, not taken from theirs.
   The card keeps the default form (its mirror is a later step), so the default is unchanged.
   `friction_step_tests.cpp` holds it.
8. **Dry cells and outputs.** Under `dry_depth_m` the momenta are set to zero. The outputs are the
   final state's: the speed, the bed stress ρ g n² |**u**| **u** / h^(1/3), and the dissipation.
9. **The carried quantities' sources**, below.

**The step's length**, and why depth stays non-negative (*derived*). At a face between reconstructed
states L and R, H_h − a⁺ h_L = [a⁺ h_L (u_L − a⁺) − a⁻ h_R (u_R − a⁺)] / (a⁺ − a⁻) ≤ 0, since a⁺ ≥ u_L,
a⁺ ≥ u_R and a⁻ ≤ 0; likewise H_h ≥ a⁻ h_R. So what leaves a cell through each of its four faces is at
most the face's speed times that side's reconstructed depth, which the reconstruction keeps at or under
the cell's own, and every face speed is at most max(|u| + c) (x) or max(|v| + c) (y) over the cells.
Then h' ≥ h (1 − 2 Δt/Δx (A + B)), non-negative for Δt (A + B)/Δx ≤ ½; C = 0.45 leaves room under it.
Positivity of the hydrostatic reconstruction under the homogeneous solver's step condition is
Audusse et al. (2004)'s result, read here through the 2016 paper; this is the same argument for the
flux used. The same bound makes a carried concentration a convex combination of its neighbours'
(the depth after the outflow alone is non-negative), so **the transport** makes no new extremum. The
rest of the step can: a drain, a sink and the ground's take remove water and leave the carried
amount, so the concentration rises; a cell drained to nothing keeps a stranded amount with no water
to carry it; and a cell under the dry depth still exports mass at a face but no carried quantity.
Whether a sink takes its share of what the water carries is the design's to decide (W173).

**Edges.** Each of the four has a kind, chosen an edge by the caller (`Config::edges`), and every
kind but a wall counts what crosses it **one sum an edge** (`Ledger::edge_out_m3`, west, east,
south, north, out positive; W251, as the card keeps them since W228) and all of them together
(`Ledger::open_edge_out_m3`, and each quantity's `CarriedLedger::open_edge_out`). The last four
kinds are the baked edges a live reach meets the baked answer through ([ADR-0083](../adr/0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md),
decision 4; "What a live reach's two ends meet", below); what each imposes is read at every step
from `Inputs::edge_discharge_m3_per_s` and `Inputs::edge_level_m`, since a station's answer may
change with a date or a re-solve. Each is a ghost cell standing on the edge cell's bed, reconstructed
and fluxed as any face is; they live in functions of their own (`ghost_edges`, `ghost_face`,
`edge_face_x`, `edge_face_y`) so that a change to the interior's faces and a change to an edge meet
in small hunks.

| kind | the ghost | for |
|---|---|---|
| `closed` | the edge cell, its normal velocity negated: the mass flux is zero to the bit | a wall |
| `open` | the edge cell copied | a supercritical outflow, which takes no condition from outside; elsewhere it brings water in from nothing where the edge cell's flow points inward (W229) |
| `outflow` | the copy where the edge cell's flow points out or is still, the wall where it points in, so the mass flux is the cell's own outflow or zero to the bit | a dry bank; nothing ever comes in (W229) |
| `flux` | the discharge's share (below) coming in normal to the edge, at the depth that keeps the cell's outgoing characteristic | a subcritical inflow |
| `stage` | the level held, read against the cell's bed, with the normal velocity that keeps the cell's outgoing characteristic; a dry cell's body beyond stands at rest | a subcritical outflow, or a still body's level |
| `critical` | critical depth for the cell's specific energy, 2/3 of h + u_out²/(2g), leaving at its celerity | a brink onto a steep baked reach |

*Derived* here, from where the information travels (at u ± √(g h), [grounding §1](../experiments/water-state-grounding.md#the-shallow-water-equations);
the Riemann invariants of the one-dimensional equations): at a subcritical edge one characteristic,
u_out + 2√(g h) with u_out the velocity out of the rectangle, reaches the edge from inside and the
other comes from outside, so the ghost takes one number from the baked answer and keeps that
invariant from the cell. **The flux edge's** ghost carries q in, so u_out = −q / h_g, and
−q / h_g + 2√(g h_g) = u_out + 2√(g h): in s = √h_g, F(s) = 2√g s³ − r s² − q = 0, with one positive
root for q > 0. F is convex right of its root, so Newton's steps from any point right of it fall to
it monotonically, and F(s) ≥ s²(2√g s − max(r, 0) − q) ≥ 0 for s ≥ max(1, (max(r, 0) + q)/(2√g)),
which is where they start; they stop at the first step that does not fall, so the root is + − × ÷
alone and the same bytes everywhere. A dry cell has r = 0 and the ghost is (q/(2√g))^(2/3) deep. At
a steady state the cell is the ghost (the invariant and the discharge are both the cell's), so the
face passes exactly q. **The share**: the edge's discharge goes over its wet cells by each cell's
conveyance h^(5/3)/n (Manning's law per strip of the section, as a woken tile's start shares a
station's discharge), summed along the edge in order, and evenly when no cell is wet; the momentum
is normal to the edge. **The stage edge** keeps the same invariant: u_out,g = u_out + 2(√(g h) −
√(g h_g)), so a cell already at the level is its ghost to the bit and a pool at rest behind it stays
at rest to the bit (the case). **The critical edge** is the brink's control: for the cell's specific
energy E the discharge is the most that energy passes, at critical depth 2E/3 (Chow 1959, ch. 3),
so a still pool spills over it as over a broad crest, and at a steady state the hydrostatic drawdown
ends at critical depth there (the real brink's 0.715 d_c is non-hydrostatic and the picture's to
draw, "Falls live in the mixed tier"). The ghosts' speeds join the step's limit, so the positivity
argument above covers their faces; `stable_step()` reads the cells alone, and given a step's inputs
the ghosts too (W436). Water that comes in carries
the edge cell's concentration, as the open edge's copied ghost does. **The outflow-only edge mirrors
an inward flow** where W229's row asked for the ghost's inward velocity clamped to zero, because
the central-upwind flux passes part of a cell's own flow through a ghost at rest: with equal depths,
the cell flowing in at w and the ghost still, a⁺ = c, a⁻ = −(w + c) and the mass flux is
−c h w / (2c + w), about half the cell's inward flux while the flow is subcritical (*derived*);
against the mirrored ghost the two terms cancel to the bit.

**An edge's kind cell by cell** (W280, W305). A side's kind may change along it, which is
ADR-0083's predicate beside baked water carried to the cell: a cell of the channel's wet reach
takes the station's share (a flux or a stage run), a cell of its dry bank is outflow-only.
`Config::edge_runs` gives each side a run-length list (`EdgeRun`, a kind and a count of cells from
the side's low end), read once by `edge_kinds()` into a kind an edge cell in the ghosts' order; an
empty list is `Config::edges`' one kind, and a list whose runs are all one kind is that kind, the
same bytes. The ghosts were per cell already; now the kind is too: a face reads its own cell's
kind, a side's discharge is shared over its flux cells alone (by conveyance, evenly over the flux
cells when none is wet), its level is held at its stage cells, and its sum counts every cell that
is not a wall. A side keeps one discharge and one level (`Inputs`), its flux cells' and its stage
cells' alike, unless its runs carry values of their own ("A value a run", below). A
discharge given to a side with no flux cell, or a level to one with no stage cell, is not read, as
neither is on a side of another kind today: a caller may fill all four sides' inputs, and refusing
an unread value would make that a fault, which the inputs' check keeps for values it would use.
A list that does not cover its side (a run of no cell, a kind the enum lacks, counts that do not
add up to the side's cells) is refused by the step, as inputs that do not fit are, and by the
card's `create`. **The card** (W305) takes the same lists, through `DeviceStep::create` and
`LiveWater::create` (`DomainDesc::edge_runs`): a side of one kind keeps its kind's nibble in
`StepParams::edges` and runs the path it ran before; a split side's nibble is `k_edge_by_cell`
(15), and its cells' kinds, its flux cells' count and its level stand behind the ghosts in the
ghosts' buffer (`cell_kind` in `water_step.slang`), so `StepParams` keeps its size. The step's
module compiles in 321 MB and 1.6 s against 312 MB and 1.7 s before (`water_step.cost`, uncached,
2026-12-09). A side of one kind costs the reference what it cost: the bench's grids, walled all
round, step in 8.82 and 38.0 ms at 256² and 512² over the lumpy bed against 8.97 and 38.3 ms
before, and 6.63 and 29.7 ms over the flat one against 6.82 and 29.6 (`msvc-release`, the median
of three runs a side interleaved, 2026-12-09, beside other builds: upper bounds).

The cases (`edge_runs_tests.cpp`, and water_live's `edge_runs_device_tests.cpp`), as they read on
2026-12-09. A side named by one kind steps the bytes of a list of one run and of three runs of
that kind (the lumpy case, 549 steps, the hash and every sum equal), on the reference and on the
card (303 steps, the hash equal); lists that do not fit are refused by both. W280's stream (a 40 ×
32 grid, entering by four cells of the north side between walls and leaving by four of the south
between outflow-only banks, west and east walls) closes its account to 5e-15 m³ of the 10.3 m³
involved over 240 s (held to 1e-12 of it), keeps its banks dry to the bit, passes 1.2 m³ in and 1.2 m³ out over its last
60 s (5e-7 apart, held to 2 %), and mirrors across its axis to the bit (held to 1e-9). The card
on a domain with three sides split (a flux run between walls; outflow-only, critical and stage
runs; open, outflow-only and wall runs) takes the reference's 592 steps in each of its three
forms, its balance within 1.3e-7 m³ against a bound of 4.8e-4, and its depth and along-axis
momentum within 2.8e-7 and 3.6e-7 in L1 against 7.1e-5; the across momentum is reported (8e-7),
as the baked edges' case reports it. Read cell by cell wrong (a cell's kind taken from its
neighbour's), the reference's stream and the card's split case fail.

**A value a run** (W316). Two stations may meet one side (two streams leaving one tile's side),
so a side's runs may carry their own values: `Inputs::edge_run_discharge_m3_per_s` and
`edge_run_level_m`, a span a side, empty or one value a run of that side's list. A flux run's
discharge is shared over that run's flux cells alone, by conveyance summed over the run in the
side's order (evenly over the run's cells when none is wet), and a stage run's level is held at
that run's cells; a run of another kind's value is not read. A side given its runs' discharges
does not read its one discharge, nor its one level when given its runs' levels, so neither is
checked; the runs' values are checked as the side's are (a flux run's finite and not negative, a
stage run's finite), and a span whose length is not its list's, or a value for a side named by
`Config::edges` alone (which has no runs), is refused. A side of one flux run (or one stage run)
given that run's value steps the bytes of the side given it: the run's sum is the same additions in
the same order. **The card** takes the same spans through `DeviceStep::set_edges(..., EdgeRunValues,
...)`: a side of one flux run (one stage run) folds its run's value into its one value, so it runs
the path and the bytes it ran; a side of two or more is *valued*, reads each cell's run's value
from a block behind the kinds (each side's valued bits, first run and run count, a run an edge
cell, a value and a flux count a run; the shader's `runs_word`), and takes `k_edge_by_cell`'s path
even when its runs are all one kind. `create` makes that block wherever a side's list holds two flux
runs or two stage runs, beside the split sides' kinds, so a list of several runs of one kind now
carries the block (and its graph reads the ghosts' buffer) while its nibble, and so its arithmetic,
stays its kind's until values a run are set. The edges' pass sums a valued side's flux runs one
after another, each in the order the side's sum takes (a thread's stretch of the side's cells, then
the threads in order, counting the run's flux cells alone), into a workgroup slot a run, so
`set_edges` refuses values a run for a side of more than 256 runs. Nothing changes for a domain
whose sides carry no values a run: no case before W316 moves (the one that reads a list of several
runs of one kind, `edge_runs_device_tests.cpp`'s, keeps its kind's nibble and bytes). The step's
module with these lines compiles in 313 MB and 2.4 s (`water_step.cost`, a cache miss, 2026-12-18,
beside other builds, so the seconds are an upper bound; that run's log was not kept) against
W305's 321 MB and 1.6 s.

The cases (`edge_run_values_tests.cpp`, first run 2026-12-18 in msvc-debug, and water_live's
`edge_run_values_device_tests.cpp`, first run on a card 2026-12-19 in msvc-release). The stream above, its north discharge and its
south level given as its runs' values (the other runs' values and the sides' one values NaN, none read), is the stream given them as the
sides' to the bit (the hash, the steps and every sum), and so is a north side of one flux run of the
whole side; on the card the split case given its west discharge and its east level as runs' values
is the same bytes after 10 s. Values that do not fit are refused, on the reference (one short, a
flux run's negative, NaN or unbounded discharge, a stage run's unbounded level, a value for a side
with no list) and on the card, which also refuses its values a run to a side of 258 runs (and takes
that side's one discharge). **Two streams over one side**: a 32 × 32 grid of 0.25 m cells holds
two L-shaped grooves, each entering over a flux run of the north side (0.02 and 0.05 m³/s) and
leaving by a stage run of its own side (west, east), so the ledger's west and east sums are the two
streams apart; over 240 s the account closes to 1e-12 of the water involved, the banks stay dry to
the bit, and over the last 60 s each side passes its own run's discharge to 2 % (at a steady state a
flux face passes its share exactly; the settling is the stream's, damped over about 26 s). Read on
2026-12-18: 6,701 steps, 16.80 m³ in, 4.726 out west and 11.74 east, the account −3.0e-13 of
34.82 m³, and the last 60 s 1.2 m³ west and 3.0 east, each its run's discharge to the six figures
printed (that run's log was not kept; a run on 2026-12-19 printed 4.7255 out west and 11.7355
east, the same to the figures above); the stream given its runs'
values was the stream given its sides' to the bit (404 steps in 20 s, in both forms). Made to fail
once (2026-12-19) with each run's discharge shared over all the side's flux cells by conveyance,
the last 60 s passed 0.511 m³ of 1.2 west and 1.723 of 3.0 east, −57 % and −43 %, 29 and 21 times
the bound; read instead as the side's one discharge shared over both runs (the form before W316,
not run), the two inlets would take near 0.035 each, about +75 % and −30 %. The card holds the
two streams, and a west side of two flux runs of one kind given 0.02 and 0.06, to the reference at
W175's bounds as the split case is (the depth in L1; the momenta reported, since the streams
turn).

**An edge wider than its grid** (W379, 2026-12-24). An area cut into
grids that step side by side may have a flux edge that runs over several of them, and the edge has
one discharge. `Inputs::edge_whole` names that whole edge to a grid, a side: the conveyance summed
over all the edge's flux cells and their count, both in this grid's own cells (one twice as wide, of
a grid at twice the cell, counts for two). The side's discharge is then the whole edge's, and a
cell takes q c / S over that sum S, or q over that count where nothing on the edge is wet. The
caller takes the sum with `flux_conveyance`, the step's own expression, from the state the step
starts from; taken in the edge's order it is one grid's sum to the bit, and so are the shares. It is
refused with a count under the side's own flux cells, a sum that is negative or not finite, or values
a run on the same side, and is not read on a side with no flux cell. A count of 0, the default, is
the arithmetic without it. The card's step has no such input: its tiles are not built. The user is
[water-tiles](../experiments/water-tiles.md#seams), which also says what the weight h^(5/3)/n
supposes and what is still to be read for it (SOURCE-OWED). The case (`edge_run_values_tests.cpp`): a
side told that it is half of an edge of twice its conveyance, its cells and its discharge steps the
bytes of the side alone, wet and dry (with the whole edge not read, both part from it), and what does
not fit is refused.

**The bed and its roughness.** `Inputs::bed_m` and `Inputs::manning` are read at every step and
nothing derived from either is kept, so a step may find them changed: a bed raised or scoured, a bed
whose ripples made it rougher. The state does not move with the bed: each cell keeps its depth (its
volume), and its surface moves with the bed under it; the next step starts from that.

**The ground's store** (`Inputs::ground_*`, all three or none). Green and Ampt's rate as the
grounding page reads it ([§3](../experiments/water-state-grounding.md#3-the-ground-takes-water-until-it-is-saturated)),
f = K (1 + ψ Δθ / F), with F the water the store already holds, integrated implicitly over the step
(*derived* here: F' = F + Δt K (1 + ψΔθ / F') has the one positive root
F' = ½ ((F + K Δt) + √((F + K Δt)² + 4 K Δt ψΔθ)), finite from F = 0, so a dry soil drinks hard and
then settles towards K, with only a square root). The take is the least of F' − F, the water in the
cell and the room the store has left (its capacity, the soil's depth times its deficit, is an input),
so a full store takes nothing: the loss falls from capillarity's to K and then to nothing. The
soil's three numbers are an input field (Rawls et al.'s by texture are on the grounding page).
**The K given is the effective conductivity**, `ground_effective_conductivity_m_per_s` (W415): air
stays in the wetted soil, so the law's K is about half the saturated one (the grounding page's §3,
with its source), and a caller who has a saturated figure, a soil table's say, hands over half of it.
The step halves nothing, since it cannot tell which it was given and would halve an effective figure
twice; a saturated figure handed over whole takes water up to twice too fast. No schema field or scene
gives a K yet. The two cases below that name one use the table's saturated column, as numbers to hold
the arithmetic with.
The store does not drain or dry between wettings yet (SWMM's 2 to 14 days, the grounding page's): that
is the design's, with a store's life across a session.

**The dissipation.** Per cell, what the transport lost of the water's mechanical energy
E = ρ (h |**u**|² / 2 + g h² / 2 + g h z): D = −[(E' − E)/Δt + (G_e − G_w + G_n − G_s)/Δx], E' after the
update, with the energy's flux G carried through each face by the same central-upwind formula as the
other components (*derived* here; the residual of each cell's balance). Summed over the cells the
faces' fluxes cancel, so the total is exactly the scheme's loss of energy (`Ledger::scheme_loss_j`,
signed); in a cell it is the loss at a bore or a jump where one stands and a small residue elsewhere,
of either sign (expected to fall with the cell; measured at one grid only). `dissipation()` gives out its positive part plus the bed
friction's work ρ g n² |**u**|³ / h^(1/3) (`Ledger::friction_work_j`). At a bore it is the grounding
page's reading ([§4](../experiments/water-state-grounding.md#4-breaking-as-something-simulated)): the jump's head
loss (h₂ − h₁)³ / (4 h₁ h₂) times the flux through it, which the bore's case holds to 25 % for the
signed loss (+9 % measured) and to 50 % for the given-out figure (+27 %, larger because the positive
part drops the negative residues that cancel in the sum). **A head the scheme loses for no physical
reason is given out as dissipation too**: the loss at the hollow's wall ("The hollow") appears as a
dissipation at a calm lake's lip, and a foam fed by it would make foam there; a consequence of that
defect, which goes with it.

**The carried quantities.** Each rides the mass fluxes (step 2), and after the water's own update
(step 9) takes, in this order: what the dissipation makes, `CarriedConfig::per_joule` × D × Δt where
the speed is at least `min_speed_m_per_s` (the foam's source: the grounding page's §5 reads the cover
as proportional to the dissipation and gated by the speed that entrains air); an outside source,
`Inputs::carried_source[k]`; **the exchange with the bed**, `Inputs::carried_exchange[k]`, positive
lifted into the water and negative settling out of it, taken only as far as the water holds the
quantity; and an exponential decay over `decay_s`, its factor `det::exp(−Δt / decay_s)` the same in
every cell. The exchange is a hook and not a law: a later row (W178's sediment) computes the field
from the state's speed and bed stress before each step and hands it in, so the step stays the one
transport path and knows nothing of grains. Each quantity's `CarriedLedger` counts what it was given,
made, exchanged, lost to decay and carried out. Nothing in the step tells one quantity from another.

**A front, and the foam it makes** (W193, 2026-12-22). The whole dissipation is the wrong food for
foam: friction's work would whiten every fast run, and what the scheme smears on a smooth slope or
loses at a calm lip is no breaking ([ADR-0080](../adr/0080-water-carries-a-state.md), decision 6 and
the owner's ninth). A quantity with `CarriedConfig::fronts_only` is fed by **the scheme's own loss
alone**, its positive part, **in the cells beside a front whose surface rises as a breaking wave's**,
times `per_joule` × Δt.

*Which face is a front's* (`front_speed`, *derived*). Between a face's two reconstructed states let a
be the shallow side and b the deep one. Mass crossing a front that moves at c gives
h_a (u_a − c) = h_b (u_b − c), so the shallow water enters it at w = h_b (u_l − u_r) / (h_b − h_a)
whichever side it is on, and the front's own motion drops out: a jump standing in a stream and a bore
running up a still beach are one test. The face is a front's where w ≥ √(g h_a), the shallow side
shooting into the deep one, h_a is at least the dry depth, and the rise h_b − h_a is at least
`Config::front_rise` × h_a. Still water, a wall's mirrored ghost (equal depths), water drawing apart
and a sheet on a plane (equal speeds) give no w at all; the depths are the reconstructed ones, so a
step in the bed under a level surface is no rise. A ghost beyond a baked edge makes no front. The
deep side is not asked to be tranquil: a first-order front is spread over eight faces or so, the
leading ones shoot on both sides, and their loss is the front's too.

*The least rise* is 0.19 (`k_front_rise`), 2^¼ − 1: a jump at the undular limit, h₂ / h₁ = 2 at a Froude
number of 1.7 (the grounding page's table: weaker ones are standing waves with no white), spread
evenly over four faces; the four are the engine's choice. A front the scheme has smeared keeps its
width in cells, so for a true front the test is much the same on any cell. **For a smooth wave it is
not**: a rise between two centres is a slope times the cell, so on cells wider than the water is deep
a gentle unbroken face passes it, and the gate below is what keeps that face dark. Nor is it one
limit for every front: a jump that stands still, which the scheme holds in two or three faces, passes
at a lower h₂ / h₁ than a running bore, and by how much is owed from the built step. A test on the
whole front would need a search across cells.

*The gate* (`surface_breaks`) is ADR-0080's, as its ninth decision has it: a cell beside a front feeds
where its surface rises at `k_breaking_rise` × √(g h) or faster, 0.65, the rise being its depth after
the step's transport less its depth before, over Δt. No plane is kept for it. It lights a bore that
moves and keeps an unbroken wave dark (a case for each). *Two things follow from it.* A first-order
front rises over the time it takes to cross the cells it is smeared on, so the rise falls as the cell
grows while the onset stays: of the loss beside the same bore's front 98.5 % passes on 0.1 m cells and
**none on 0.25 m, the live scenes' size** (2026-12-23, a case that holds neither): there a moving bore
is dark too, which goes to the owner with ADR-0091. And **a jump that stands still
raises its surface nowhere, so the gate keeps it dark**: a stream's white below a weir or in a riffle
is not made, which a case holds so that the choice is visible.

*The standing term*, `CarriedConfig::standing_fronts` (**off unless asked for**; proposed to the owner
as [ADR-0091](../adr/0091-a-standing-jump-feeds-the-foam.md), roadmap T391). With it the cells beside
a face where the water passes from shooting to tranquil **over the ground** feed as well
(`front_stands`: u_a² ≥ g h_a on the shallow side and u_b² < g h_b on the deep one), whatever their
surface does. A bore running into still water does not shoot over the ground ahead of it, so the term
adds nothing there. What feeds is the loss in the two cells beside the one face that passes: 99.6 % of
the jump's whole loss in the case's jump (2026-12-23).

*The speed that takes air in*: `min_speed_m_per_s` is compared with w and not with the cell's own
speed, since the speeds at which air starts to be drawn in are given against the water being struck,
and the deep side of a jump, which is where the loss falls, moves slowly.

*The foam* is `foam_config(config, water, plume_depth)`: amounts are metres of air (a volume an area),
made at 0.2 / (ρ g d) a joule for a plume d deep, where the water enters at 1 m/s or faster, and
fading in d / 0.25 m/s in fresh water (one second for 0.25 m) or in 2.6 s in salt. **The share of
0.2, the metre a second and the quarter metre a second are the engine's own, unread**; the grounding
page has the ranges published for each, by secondary readings (the share is the middle of the surf
zone's), and how each was read ([the foam's numbers](../experiments/water-state-grounding.md#the-foams-numbers)).

*What it costs when no quantity asks*: nothing. The per-face speeds (w, its sign negative where the
front also stands) are two arrays made only for a solver with such a quantity, and every other
configuration takes the arithmetic it took, which the slope's pinned bytes (two carried quantities,
the first fed by the whole dissipation) hold.

**Faces given by a finer grid** (W195, 2026-12-24;
[water-nested-tiles](../experiments/water-nested-tiles.md)). Where a grid of cells twice as wide
meets a finer one, the finer grid's step computes the faces between them and the coarser takes the
sum: `Solver::x_face` and `y_face` read a step's fluxes, `join_faces` (`levels.h`) makes two into
one, and `Inputs::edge_faces` hands them, a run a side, to a side whose cells there are walls. They
replace the wall's fluxes before the update and are counted in that edge's sum, so the ledger closes
over them. Refused on cells that are no walls, past the side, not finite, or for a solver with
carried quantities. A step given none runs two loops over empty lists more. `coarsen` and
`refine` make four cells one and one four, keeping the water and the momentum; `coarse_rise` bounds
what that moves (W405). Held by `tests/levels_tests.cpp`; the seam at work is water_live's.

## The cases

`domain/water_state/tests/water_state_tests.cpp` and `hollow_tests.cpp`, each with its bound and
why. Measured on MSVC 14.51, `msvc-debug` unless named, 2026-11-25:

| case | what | bound | measured |
|---|---|---|---|
| `a lake at rest over a bed with dry islands stays exactly at rest` | 64 × 48 cells of 0.5 m, a surface at 1 m over a bed of 1/64 steps with islands at and above it, 20 s | **zero**: not one bit of depth or momentum moves (every height is a binary fraction, so every reconstruction is exact) | 0 cells moved |
| `a lake at rest over an inexact bed stays at rest to round-off` | the same at 0.9 m over a bed no binary fraction holds | surface within 1e-13 m, no speed over 1e-11 m/s | 1.1e-16 m, 1.9e-15 m/s |
| `a dam breaks on a wet bed as Stoker's solution, first order` | SWASHES §4.1.1: 10 m, dam at 5 m, 5 mm on 1 mm, 6 s; 200, 400, 800 cells | L1 order ≥ 0.5 between each pair (a first-order scheme's floor at a shock); 800-cell relative L1 ≤ 0.0045 (measured and 15 %) | 0.01197, 0.00693, 0.00394; orders 0.79, 0.81 |
| `a dam breaks on a dry bed as Ritter's solution, first order` | SWASHES §4.1.2 | the same floor; ≤ 0.0058 | 0.01228, 0.00798, 0.00502; orders 0.62, 0.67 |
| `water is counted to the last cell through wetting, drying, the ground and an open edge` | 48 × 40 cells of 0.5 m, 0.3 m released down a rough 2 % slope, n 0.03, a spring, a drain, sand on the east half (K 236 mm/h, ψΔθ 17 mm, a 10 mm store), an open east edge, 60 s | surface + ground + out − initial − sources within 1e-12 of the water involved; no negative depth; cells wetted, the drain's dried, stores filled and none over capacity | 2.8e-14 m³ of 36 m³; 2.4 m³ to the ground, all 960 stores full |
| `the ground takes ponded water at Green and Ampt's rate until it is full` | 1 m ponded over loam (K 13.2 mm/h, ψ 88.9 mm, Δθ 0.3) for an hour; a column with a 20 mm store | Green and Ampt's cumulative closed form within 1e-3 of itself; the small store stops at its capacity | 35.973 mm against 35.975 mm; 20 mm |
| `a raised bed keeps each cell's water and a rougher bed is read at once` | the dyadic lake at 0.5 m; at 2 s the bed under a block raised 0.125 m and Manning's n on another patch doubled; 400 s more | volume to 1e-12; surface range and its gap to the level the volume gives over the new bed under 1 µm, no speed over 1 µm/s | volume 2e-13 m³; range and gap under 1e-9 m; 4e-14 m/s (peak 0.14 m/s) |
| `two carried quantities are counted and the step does not know which is which` | the rough slope with a foam made by the dissipation (decay 4 s) and a sediment settling and lifted, 30 s; again with the two swapped | each account closes to 1e-12; swapped, every byte of each quantity and of the water is the same | foam 0, sediment 1.9e-14 |
| `a carried concentration makes no new extremum` | a concentration in [0.2, 0.8] over a dam's break on a bumpy bed, 20 s | inside [0.2, 0.8] to 1e-12 in every cell over 1 µm deep | 0.20023 to 0.79940 |
| `a bore's dissipation is the jump's head loss times the flux through it` | Stoker's case at 800 cells, 4 s to 6 s | the step's loss rate within 25 % of Bélanger's; the given-out dissipation within 50 %, four fifths of it within 0.5 m of the bore | +9 %; +27 %; 93 % |
| `a dam's break makes foam at its bore, as much as the bore's loss pays for` (W193, `foam_tests.cpp`, with the nine rows after it; measured 2026-12-23) | 1 m onto 0.2 m, 400 cells of 0.1 m, 2 s | what the account gained within 1e-9 of the sum, step by step, of the loss in the cells beside a front whose surface rises past the gate, worked out again outside the solver; more than none in the last half second; none behind the dam, 1e-6 ahead of the bore; four fifths of the loss within a metre of the bore is beside a front | 91 % |
| `how much of a bore's loss passes the gate, by the cell` | the same dam on 0.1 m and on 0.25 m cells | the account within 1e-9 of what the gate says, and the standing term adding nothing to a running bore; the share of the loss that passes from 1.5 to 2 s is **reported and not held** | 98.5 % on 0.1 m, **0 on 0.25 m**, for the owner with ADR-0091 |
| `the foam's account closes and its bytes are one on every toolchain` | the dam on 0.1 m, and along y | held + out + decayed = made to 1e-12; the state's hash pinned; along y the same foam to 1e-12 | pinned on MSVC, held by GCC and Clang 2026-12-23 |
| `a standing jump is dark under the gate and white with the standing term` | 0.2 m at 4.43 m/s into 0.8 m, held by the level downstream, 10 to 12 s | the loss beside its front within 2 % of ρ g q (h₂ − h₁)³ / (4 h₁ h₂); under the gate alone no foam to the bit; with the term what the loss beside the passing face pays for, to 1e-9; none upstream | 99.6 % beside the front, all of it fed by the term |
| `a bore too slow to take air in makes no foam` | the dam at 1/200, 5 mm onto 1 mm, 0.14 s | zero; not zero with the least speed taken away | 0 |
| `water that loses energy with no front makes no foam` | a run on a 5 % plane, a calm sill, a wave of 0.3 m on a metre that breaks into a weak bore, a smooth wave of 6 cm on 10 cm of water on 0.25 m cells stopped before it breaks; the least speed taken away, with the standing term and without | zero | 0 |
| `a still pool makes no foam at any tick` | two pools and a wall over a stepped bed, 600 steps | zero | — |
| `a patch of foam with no source fades by e in its stated time` | still water, fresh and salt | 1e-12 | — |
| `a front's speed is the water's into it, whoever watches and from any side` | the closed form's jump, standing and drifting, both ways round; six faces that are none | 1e-12; zero | — |
| `a jump that stands is told from a bore that runs` | the same jump standing, both ways round, running and drifting; a metre of water rising a hundredth either side of the onset, still and falling | yes or no | — |
| `a bowl's water sloshes as Thacker's planar surface` | SWASHES §4.2.2, one period at 0.08 and 0.04 m cells | L1 order ≥ 0.5, the check with teeth; the finest L1 ≤ 0.20 and its mean velocity's error ≤ 0.24 of the speed are regression pins (measured and 15 %), not bounds of correctness | L1 0.324, 0.173 (order 0.90); velocity off 0.41, 0.21 |
| `a hollow fills to its lip and spills at critical depth over it` | W176's geometry (below), 0.125 m cells, Q 0.1 and 0.02 m³/s, both starts, 900 s; optimised builds only | critical flow on the lip, settled, outflow, count, both starts, the crest energies' ratio (below); the lake's level is not held | below |
| `a hollow at twice the cell is recorded beside it` | the same at 0.25 m, Q 0.1 | the same less the lip | below |
| `a hollow's crest in one dimension` | the section alone, one cell wide, q 0.05 m²/s | critical flow on the lip; the depth lost across the wall within 25 % of q Δz / (h_L abs(a⁻)) | below |
| `a hollow's lake stands at E_c plus the crest's friction over a vertical wall` | the same run against W176's bound on the lake's level | **an expected failure** (`doctest::should_fail`): it fails today; the day it passes the suite fails and says a scheme holds moving water over a step | fails, as expected |
| the bumps, the sill, the ledge, the perturbed and emerged lakes, section 8's graded and wall hollows | W199's cases (below) | the lakes, the ledge and the graded hollow held; the bumps and the sill reported | "Moving water over a bed that steps" |
| `a dam break's bytes over a flat bed are the same on every toolchain` | Stoker's 800-cell run's hash | the hash MSVC gave, 11759616244214831310 | pinned |
| `the same bytes twice and at any thread count` | the rough slope with everything on, 20 s: twice on one thread, once on four workers three rows a job | the same state hash all three times | equal |
| `the slope's bytes are the same on every toolchain` | the same run's hash | the hash MSVC gave, 8090025143624673352 | pinned |
| the steep bed (W260) | `steep_bed_tests.cpp`: a lake on a 45° bank, a uniform sheet at six slopes, a dam break down a slope; the push's cap ([ADR-0086](../adr/0086-the-film-push-on-a-falling-bed-capped-at-a-cell.md)): a film at a riser of 40 and 10 cells' width gaining at most 1.1 g Δt in its first tick, and a lake over stairs of risers three cells tall unmoved to the bit; `film_push_tests.cpp` (W292): a small grid through the push's edge values stepped to the branching form's state hash, which another form of the push must give to the bit | [the cases](../experiments/steep-slope-form.md#the-cases-before-and-after) | |
| the drop's caps (W309) | `vertical_drop_tests.cpp`: the drop at three ratios and two grids under the cap at 45°, 30° and none | each steady; toe 30° > 45° > none per grid; none the same at both grids, 45° 2 % deeper at the finer | ordered |
| the friction over a step (W264) | `friction_step_tests.cpp`: the six sheets at the reference's own step, fully implicit; one stiff step on a flat bed | within 5 % of the normal depth and nearer than the default; each form its closed form to 1e-14 | |
| `a step refuses inputs that do not fit the grid` | a bed of the wrong size | nothing changes, the step returns 0 | |

The dry bed's error is larger and converges more slowly than the wet one's: at the front the depth
falls to zero as the fan's square and the first-order scheme smears it. The bowl's slosh is damped
by the scheme's numerical dissipation (its mean velocity is 21 % short of the closed form's after one
period at 4 cm cells). A second-order form has all these numbers to beat.

**The baked edges' cases** (W229, W251), `edge_tests.cpp`, measured on MSVC 14.51 `msvc-debug`,
2026-12-03, and with W260's push 2026-12-05 (the cases' own runs; the knocked edges' figures are not re-read). The channel is 3.5 m wide (14 cells of 0.25 m) and 100 m long (400), Manning's n 0.04,
Q 0.10 m³/s, walls along its sides; it starts on the profile it is held to with the discharge in
every cell, settles 300 s and is read over 60 s more; depths are each section's mean. The closed
forms are the wide channel's (*derived* from Manning's law with the hydraulic radius taken as the
depth, which the walls' friction-free cells make exact here): normal depth h_n = (q n / √S)^(3/5),
q = Q / b; critical depth h_c = (q² / g)^(1/3); and the drawdown towards a brink is the gradually
varied flow equation dx/dh = (1 − q²/(g h³)) / (S₀ − n² q² / h^(10/3)) (Chow 1959, ch. 9; the M2
curve), integrated from h_c upstream by Simpson's rule in h. The bound is the row's,
max(0.05 h, 1 mm), and every discharge within 0.5 %.

| case | what | bound | measured |
|---|---|---|---|
| `an outflow-only edge takes nothing in where a source pushes towards it` | 32 × 8 flat cells, 5 cm deep, a source on the west column, 3 s; the same with an open west edge | the outflow-only edge's sum never falls and ends exactly 0; the open edge took water in (the defect W229 names); both accounts to 1e-12 | 0 (the open edge took in 0.0249 m³) |
| `a basin draining through an outflow-only edge drains as through an open one` | 24 × 8 cells sloping to the west edge, 20 s | the same state hash both ways | equal; 0.521 m³ out |
| `a straight channel settles on Manning's normal depth between a flux and a stage edge` | S 2e-4, flux west, stage east at bed + h_n | every section within max(0.05 h, 1 mm) of h_n (0.2210 m); discharge out and at mid-reach within 0.5 % of Q | worst 0.025 mm (bound 11.05); out +0.001 %, mid −0.12 % |
| `the channel at the forest stream's steepest slope reports its departure` | the same at S 5e-4 (h_n 0.1679 m) | the same | worst 0.094 mm at 99.6 m (bound 8.40); out +0.003 %, mid −0.24 % |
| `a channel ending at a critical edge settles on the drawdown to critical depth` | S 2e-4, flux west, critical east | the brink's depth (2/3 of the last cells' E) within max(0.05 h_c, 1 mm) of h_c 0.0437 m; every section, the brink's own included, within the bound of the drawdown's depth there (the scheme and the M2 curve are both hydrostatic, so the 4 d_c the mixed tier's settle check leaves out behind a real brink, "Falls live in the mixed tier", is not left out here); discharges 0.5 % | brink 0.0439 m, off 0.24 mm (bound 2.18); worst 2.36 mm at 0.375 m (bound 3.10), 0.37 mm at 90 m; the last cell −1.79 mm (bound 2.75); out +0.18 %, mid −0.31 %; its edge knocked to open: brink 0.124 m, worst 131 mm, out −44 % |
| `a channel started 5 cm over normal depth settles on it` | the first channel started at h_n + 5 cm in every cell, 600 s | as the first channel, and the discharge in within 0.5 % | worst 0.025 mm (bound 11.05); out −0.007 %, mid −0.12 %; flux edge knocked to open: worst 20.0 mm, in and out −84 %; to a wall: worst 21.3 mm, in 0; stage edge knocked to open: worst 92.9 mm, out −19 % |
| `a backwater behind a stage edge passes the flux edge's discharge` | the first channel started at h_n, its stage edge 5 cm over h_n's level, 960 s; the M1 backwater integrated upstream from the stage by fourth-order Runge-Kutta in 1 cm steps (Chow 1959, ch. 9) | every section within max(0.05 h, 1 mm) of the M1 profile (0.271 m at the stage to 0.262 m 100 m up); in, out and mid-reach within 0.5 % | worst 0.012 mm (bound 13.55); out +0.012 %, mid −0.06 %; stage edge knocked to open: worst 30.4 mm, out −21 %; to a wall: worst 251 mm, out 0; flux edge knocked to open: worst 10.7 mm, within its bound, but the reach runs backwards, out −0.0093 m³/s |
| `a channel started at normal depth draws down to a critical edge` | the third channel started at h_n in every cell, 1800 s | as the third channel | brink 0.04385 m, off 0.19 mm; worst 2.41 mm at 0.375 m (bound 3.10); out +0.004 %, mid −0.38 %; critical edge knocked to open: brink 0.230 m, worst 290 mm, out −16 %; to a wall: brink 0.508 m, worst 707 mm, out 0 |
| `a pool at rest behind stage edges stays at rest to the bit` | 32 × 24 cells of dyadic bed and an island, level 0.5 m, stage edges west, east and north at it, 20 s | **zero**: the state hash unchanged, every edge's sum exactly 0 | 0 in 788 steps |
| `each edge's sum closes the account` | 40 × 24 cells of 1 % slope, a flux edge (0.05 m³/s), a critical one, an outflow-only one and a stage one, a spring and a drain, 60 s | the four sums add to the total to 1e-13 of the water involved; surface + each edge − initial − source within 1e-12 | 3.5e-14 of 13.4 m³; the flux edge took 3.0003 m³ of the 3 asked |
| `the baked edges' bytes are the same twice, at any thread count and on every toolchain` | that run's hash, twice on one thread, once on four workers | equal, and the hash MSVC gave, 9606666158137184278 | pinned |
| `a step refuses a flux edge's negative discharge and a stage edge's unbounded level` | | the step returns 0 and nothing moves | |

The first three channels start on the answer they are held to, so they hold that an edge leaves a
settled reach alone; the three after them (2026-12-04) start 5 cm off it and must reach it, so each
edge has to do its work. Each settles for the time its slowest mode needs to fall to a tenth of the
discharge's bound, derived in the case: the gravity seiche damped at τ = q / (g h S_f) (66 s at
h_n, 106 s in the backwater's deepest water) and the drawdown's diffusive wave, D = q / (2 S_f),
τ = 4 L² / (π² D) = 215 s; at the first channels' 300 s they read 1.5 %, 13 % and 21 % off Q, as
those modes say. In `msvc-debug` the three take 50, 85 and 126 s. Each was run with an edge kind
knocked out by a temporary hook in the step (never committed): every one failed with its own edge
replaced by an open edge or a wall, as the table says.

The existing closed and open edges are byte for byte what they were: the two older pins stand.

## The hollow

W176's specification of the tie between a simulated lake and the steady solve's level (roadmap W176;
its section of the grounding page lands with that row): an 8 × 8 m hollow with a flat floor 0.5 m
under the sill and vertical walls, a crest 2 m wide and 0.5 m long at the sill's height, a 5 m channel
falling at 0.1 to a free edge, walls elsewhere; Manning's n 0.01; a source of Q over the hollow's
first metre; from the plan's level (2 cm under the sill) and from 2 E_c over it; 900 s of world time.
The crest's closed form: y_c = (q²/g)^(1/3), E_c = 1.5 y_c (0.0951 m at Q = 0.1, 0.0325 m at 0.02),
the friction over the crest at most 1.2 and 1.8 mm, the bound max(0.05 E_c, 1 mm). `run_hollow`
returns everything a run measured, so W176's comparison against the steady solve is a case beside
these on the same runs.

**What holds** (`msvc-release`, the four runs on threads of their own): the crest's last column of cells stands at the critical section's specific energy, 0.0947 m against E_c = 0.0951 m at Q = 0.1 (its depth 0.0644 m against y_c = 0.0634 m; before W260's push, not re-read with it in an optimised build, [what else moved](../experiments/steep-slope-form.md#what-else-moved)) and 0.0322 m against 0.0325 m at Q = 0.02, inside the bound; the lake is settled (its 10 s mean moved 9e-9 m and 1.5e-5 m over the last τ, its range over the last 10 s 1.3e-9 m and 1.4e-6 m); the outflow over the last 10 s is 0.1000 and 0.01999 m³/s; the water is counted to 1.3e-11 m³ of 90 m³ and 1.6e-11 of 18; the two starts end within 2e-5 m of each other; and the crest energies' ratio is 2.944 against the law's 5^(2/3) = 2.924, inside the two bounds' sum (0.29). (The lakes' levels' ratio, 2.728, would pass the same test, but for the wrong reason: each level is wrong by the step's loss.) A run is 81,142 and 73,971 steps; the four took 86 s on four threads in `msvc-release` on a shared machine. At 0.25 m cells the lip's column reads 0.0927 m (the crest two cells long, not asserted) and the lake 0.1309 m.

**What does not: the lake stands too high, because of the step.** The lake's level over the sill is
0.1315 m at Q = 0.1 (38 % over E_c) and 0.0482 m at 0.02 (48 % over), at 0.125 m cells and the same at
0.25 m (0.1309 m; 0.1292 m with W260's push), from both starts — far outside W176's bound of 5 % of E_c, so that part of W176's
specification **fails today and is not asserted**; the case prints it. The one-dimensional case
places it: with no sideways contraction the crest's last cell stands near y_c (0.0608 m against
0.0634 m) with the critical section's specific energy (0.0953 m against 0.0951 m) — the flux sets
critical flow on the lip, as W176's specification expects — while the lake stands at 0.1276 m (with W260's push; 0.0644, 0.0947 and 0.1279 m before, [what else moved](../experiments/steep-slope-form.md#what-else-moved)): a head
of 0.032 m (34 % of E_c) is lost at the hollow's upstream face, where the bed steps up 0.5 m under
0.13 m of water; the entrance's contraction in two dimensions adds about 4 mm.

**Why** (*derived* from the scheme and the cases; the published account below is read only as far as
its abstract). At the face between the lake's last cell (depth h_L, speed u_L) and the crest the
reconstruction (3.3) hands the face the lake's speed on the depth over the crest, H = h_L − Δz, so
the face's left state carries only q H / h_L of the discharge q. In a steady state the rest can come
only from the central-upwind mass flux's numerical viscosity, a⁺a⁻ (h_R − h_L)/(a⁺ − a⁻), which needs a
depth difference across the face of about H − h_1 ≈ q Δz / (h_L ∣a⁻∣), a⁻ ≈ u_L − √(g H): 0.037 m at
Q = 0.1 (39 % of E_c) and 0.014 m at Q = 0.02 (42 %). Δx does not appear in it, which is why the
loss does not fall with the cell (0.1315 m at 0.125, 0.1309 m at 0.25) and why a second-order form,
which still meets a step at a face, would not remove it. The one-dimensional case holds the measured
H − h_1 to this within 25 %. Sun and Xing (2023, arXiv 2308.09265; abstract read) describe the same
artifact for first-order schemes at a discontinuous bed: a spurious spike from the numerical
viscosity in the water height at the step, which refinement does not shrink and which for subsonic
flow makes the scheme converge to a wrong solution; they propose a central flux for the mass at the
step. A lake at rest is exactly at rest over the step; a lake that carries an outflow over it is
not at the right level.

**What it asks of the scheme.** A reconstruction that keeps moving steady states, not only the lake
at rest, at a bed discontinuity. The smallest published candidate found: Berthon and
Michel-Dansac's fully well-balanced hydrodynamic reconstruction (arXiv 2501.03975; abstract read;
its text under CC BY-NC-ND 4.0, so only what a reading of the paper itself justifies may be taken,
and nothing copied), which extends the hydrostatic reconstruction to moving steady states with any
flux and reduces to it at rest; its positivity is not stated in the abstract. To be read whole
before it is built, then held by W176's bound. **W176 is changing its specification**: a vertical
wall is a bed discontinuity on which no shallow-water scheme is owed a unique answer, so the 5 %
bound moves to a graded approach (the bed's rise across a face near the sill a small fraction of the
local depth), at Δx and Δx/2 with the error falling, and the vertical wall stays a reported case;
the graded approach is built since 2026-11-26 and passes (below).

## Moving water over a bed that steps

(Roadmap W199, 2026-11-26: the cases that will judge a reconstruction keeping moving steady states,
built and measured on today's scheme before any change to it; `moving_water_tests.cpp` and the
section 8 cases of `hollow_tests.cpp`.) A case today's scheme fails prints its numbers and asserts
only what holds and must keep holding (nothing that is not a finite number, the count, the
settling); the bound the changed scheme is to meet is a named constant beside it, not yet asserted.
The bumps are Berthon and Michel-Dansac's §6.2.2 runs (arXiv 2501.03975, read at the source for the
cases' set-up: g 9.81, (0, 25), Z = max(0, 0.05 (x − 8)(12 − x)), the start h + Z = H0 with q = q0
everywhere, q0 imposed at the left edge, h = H0 at the right where the outflow is subcritical). The
bed and the discharges are SWASHES §3.1's, but not its runs: SWASHES starts from q = 0 and, without
a shock, imposes h = 0.66 while the outflow is subcritical; these follow the paper (q = q0 from the
start, that edge free). h = 0.33 imposed at the shock case's outlet is a reading of one clause of the
paper ("if the flow is subcritical", read as the flow at the edge, Fr 0.30 there), not a value it
prints for that case. The edges' imposed values are the case's own (an open edge, and the edge cell's
discharge or depth written back after every step), so no edge kind is added. The exact depth is
Bernoulli's head solved per cell (the cubic h³ + (z − E) h² + q²/2g = 0, *derived*; SWASHES §3.1's
cubics are this with E from the outflow's depth or the crest's critical one), and the shock is where
the two depths keep q²/h + gh²/2. The error e_v = √((1/Δx) Σ |v_{i+1} − v_i|²) over neighbouring
cells, for v = q and B = q²/2h² + g(h + z), is the paper's (§6.2.2, the 1/Δx weight read in its
markup). Measured on MSVC 14.51, 2026-11-26 (the 75-cell grids in every build, the finer ones and
the hollows in optimised builds). Every number in the two tables below and in the paragraphs beside
them is the `msvc-release` build's, on the grid its row names; the 75-cell rows are the same to the
digits shown in `msvc-debug`, which runs no finer grid and no hollow.

| case | cells | e_q | e_B | max ∣h − exact∣ | the paper's hydrostatic first order (HLL, 75 cells), e_q, e_B |
|---|---|---|---|---|---|
| subcritical bump, q0 4.42, H0 2, 500 s | 75 / 150 | 0.131 / 0.0918 | 0.302 / 0.208 | 0.031 / 0.016 | Table 6: 7.73e-2, 1.79e-1 (its reconstruction: 1.06e-14, 2.73e-14) |
| transcritical bump, q0 1.53, free outflow, 125 s | 75 / 150 / 300 | 0.065 / 0.045 / 0.031 | 0.247 / 0.160 / 0.106 | 0.028 / 0.014 / 0.0073, the largest within two cells of the crest | Table 7: 3.74e-2, 1.45e-1 (4.73e-14, 4.50e-14) |
| bump with a shock, q0 0.18, H0 0.33, 1000 s | 75 / 150 | 0.091 / 0.106 | 1.18 / 1.63 | 0.013 / 0.0068 away from the shock; the shock's cell 11.83 / 11.75 m against 11.666 m | Table 8: 5.72e-2, 6.92e-1 (7.09e-2, 8.17e-1: not to improve) |
| supercritical sill: q 0.5 at 0.1 m (Fr 5.05) over 0.05 m and 2 m, 0.05 m cells, 10 s | 200 | 0.079 | 0.015 | 0.0050 | — (this case's own; the top stays supercritical, E 1.374 m against E_c + z 0.492 m) |

The errors are of the paper's order (the reference's central-upwind flux is not HLL, so they are not
the same numbers) and fall with the cell on the two smooth bumps; on the shock's they grow (e_q 0.091
to 0.106, e_B 1.18 to 1.63 from 75 to 150 cells), as they are expected to (before W260's push; with it the shock's bump reads 0.114 and 1.62 at 75 cells and the sill's e_B 0.0216, [what else moved](../experiments/steep-slope-form.md#what-else-moved)): the measure's 1/Δx weight
on a jump of fixed size grows like √(1/Δx). The same measure over the cells more than two cells from
the shock's exact place is what a scheme keeping moving states can hold to round-off: today e_q
0.021 and e_B 0.143 upstream, 0.00092 and 0.0050 downstream at 75 cells, 0.014 and 0.118, 0.013 and
0.069 at 150, printed beside `k_shock_smooth_bound` (1e-11, not yet asserted); the shock's cell
within `k_shock_cells` (two cells) of its exact place is asserted today. The depth's error on the two
transcritical bumps cannot reach round-off under any scheme: no cell centre stands at the crest (the
highest bed is 0.1986 m at 75 cells, 0.19965 m at 150), so the discrete critical section is not the
closed form's, and it is not to be bounded. The paper's reconstruction holds the two smooth bumps to
10⁻¹⁴, and `k_bump_steady_bound` (1e-11) and `k_bump_depth_bound` (1e-10, the subcritical bump's
depth) are what the change will be held to. The lakes beside a dry bed, held today and to stay held: **the dyadic lake with dry
islands, every wet cell beside an island given ±2⁻⁵⁶ m²/s**, 20 s: surface drift 0, fastest
8.0e-16 m/s, nothing clamped (held to 1e-13 m and 1e-11 m/s); **the paper's emerged lake** (its
§6.2.1: the bed exp(1 − 1/(1 − (4(x − ½))²)) on (0, 1), top 1, under a surface at 0.5, 50 cells, to
t = 1; `det::exp`): L2 errors 0 and 0 at rest (the paper's hydrostatic 1.85e-17 and 1.24e-16, its Table 4), and
q 2.1e-18 with the hair; **a slow lake against a ledge** (0.3 m at 0.03 m/s against a 0.5 m ledge
carrying a 1 mm film, closed edges, 20 s): the ledge's water never above its start (0.005 m³; 0.0044
at the end, the film draining back). And **the flat bed's bytes are pinned**: Stoker's 800-cell run's
state hash, 11759616244214831310 on MSVC, which a change to what a face does where the bed steps
must leave standing. The hash covers every plane, but the run is one-dimensional, frictionless and
wet, with no source and nothing carried, so it pins that path only; the y faces, friction, sources
and carried quantities are in the slope's pin, which is expected to move when the step changes.

**Section 8's hollows, as one-dimensional columns** (`Geometry::graded` and `wall`, `one_dimensional`:
section 8's geometry is the same across its 8 m, so a column is its run per metre at the unit
discharge; 300 s; **the level is the mean over the flat floor from 1 to 4 m, the floor less the
source's metre, and the last 20 s**: the window from 1 to 4 m is W199's reading of section 8's
"flat floor", the floor less the source's metre; the outflow is averaged over the same 20 s).
**The graded hollow passes today** as W199 holds it, both discharges, both cells, the error
falling: the bound is held as the level's distance outside the band from E_c to E_c plus the
crest's friction worked by hand, the most lenient reading, where section 8 bounds the difference
from the steady solve's single number somewhere in that band. The distance to E_c stands beside
it: at q 0.01 it is over the bound at both cells, which passes only if the steady solve's number
lies in the band's top 0.75 mm or so, so the tie to the steady solve itself (W176) may still fail
there.

| q (m²/s) | cell | graded: level over the sill | outside E_c … E_c + friction | from E_c | bound | wall: level | the wall's first-order limit |
|---|---|---|---|---|---|---|---|
| 0.05 | 0.125 | 0.09865 m (+3.7 %) | 2.31 mm | 3.54 mm | 4.76 mm | 0.12787 m (+34 %) | 0.1333 m |
| 0.05 | 0.0625 | 0.09771 m (+2.7 %) | 1.37 mm | 2.60 mm | 4.76 mm | 0.12824 m | |
| 0.01 | 0.125 | 0.03521 m (+8.2 %) | 0.92 mm | 2.68 mm | 1.63 mm | 0.04755 m (+46 %) | 0.0475 m |
| 0.01 | 0.0625 | 0.03474 m (+6.8 %) | 0.45 mm | 2.21 mm | 1.63 mm | 0.04781 m | |

Every run is settled (its 20 s mean moved under 6e-9 m over the last τ on the approach, 9e-7 m at
the wall), passes its inflow and counts its water to 1e-12. On the graded approach the hydrostatic
reconstruction carries the hollow's energy to the crest, as W199's reading of the scheme predicted:
the defect is the wall's, and the gain of a scheme that keeps moving states is to show on the bumps
and the wall, with the graded hollow the guard that nothing that worked broke. Of section 8's
asserted list these columns do not build the second start at twice the head with the two starts
within the bound of each other, the two discharges' heads in the ratio 5^(2/3), the tie to the
steady solve (W176's), or the two-dimensional run equal to the column to the bit.

## A fall as a link

(W255: `include/domain/water_state/fall_link.h`; the design is "Falls live in
the mixed tier (W256)" below and [live-falls-grounding](../experiments/live-falls-grounding.md#the-fall-as-a-link).
The ends' tiles, the sleeping end's policy and the ring on the card are
[water_live's](water_live.md#a-falls-two-ends).) A free nappe is in the air for √(2H/g) whatever its discharge, so a fall between two
live places is a **link**: the water the lip's critical edge passes in a tick lands in the pool a
fixed length of **state time** later. `FallLink` is that link with no level, position or tile of its
own; whoever steps the two places calls it once a tick.

**A tick, in this order.** (1) `release(t)`: what lands in the tick's `t` seconds of state time
leaves the ring; `add_foot_sources` turns it into a rate over the tick on the pool's cells under the
landing segment, so the step's sub-steps share it by their lengths. (2) The two places step the
tick, in either order: the pool's source was fixed before the step and the lip's sum is read after
it, so neither step reads the other. (3) `push(lip, t)`: the lip's sum over the tick, the critical
edge's own ledger sum (`Ledger::edge_out_m3`) after the tick less before it. Read before write
means **water never lands in the tick it left**; a tick longer than the delay (a world rate over
60 D: 38 on the forest stream's 2 m, 86 on a 10 m fall) lands that tick's due water at the start of
the next, counted `late_m3`, and the volume stays exact. With several links, every link releases
before any place steps and every link pushes after every place has stepped.

**The ring.** Each entry is one tick's sum, spread evenly over the state time the tick lasted and
landing the delay later: a window [end − span, end) measured from the start of the next tick to be
released. A push adds [D − t, D); a release of t moves every window t nearer and takes from each
whose window starts inside the tick. A tick at a world rate of 0 has no length: it lands nothing and
moves no window, so nothing lands while the state stands still. The delay is never a count of ticks:
at four times the world rate the forest stream's fall lands in tick 9 (from 0), where a count of 38
ticks would land it 2.53 s after it left, 1.89 s late.

**The split by length.** It is exact. A window that ends inside the tick gives all it holds; one that
starts inside it gives `held × share`, the share its window's part inside the tick. The piece is
formed so that it and what stays add to what was held exactly: rest = fl(held − estimate), piece =
fl(held − rest). When the first subtraction rounds, the estimate was under half of held, so rest is
at least half of held and Sterbenz's lemma makes the second exact; when it does not round, the
second gives the estimate back. So **an entry's pieces add up to its sum to the bit**; what a
release's sum of pieces and a full ring's merges round away is two-summed into `roundoff_m3`, so the
link's account, in + filled = out + dropped + store + roundoff, closes to the rounding of its
accumulators alone.

**The ring's size, and a ring that would overflow.** At a world rate r the ring holds at most
floor(60 D / r) + 2 entries (those wholly in the air, one partly landed, one just pushed), whatever
mix of rates of at least r came before; `fall_ring_ticks(D, r_lowest)` sizes it at load, 32 bytes an
entry (24 before an entry kept its momentum): 155 entries (5.0 KB) for the forest stream's 2 m at a
lowest rate of 0.25, 344 (11.0 KB) for a 10 m fall. The ring's size is the caller's: none is refused, and one under what the slowest rate
wants merges rather than losing water. Under the rate it was sized for, a full ring merges each new
sum into its newest entry,
the merged window covering both: no water is lost (the sum's rounding is counted by a two-sum in
`roundoff_m3`, the merges in `merges`), and the merged water's landing is smeared over at most
the merged span, never ending later than the newest sum's own window.

**The two cases, worked by hand** (the grounding's table; D = √(2H/g), Q t a tick's sum, t = r/60;
the 10 m fall is held to the whole sheet's time, and the broken sheet's longer one is the
grounding's, not built):

| | the forest stream over 2 m | a 10 m fall at 1 m³/s |
|---|---|---|
| delay D | 0.638551 s | 1.427843 s |
| first water, rate 1: tick (from 0), share of the first sum | 38, 0.6869 | 85, 0.3294 |
| first water, rate 4 | 9, 0.4217 | 21, 0.5824 |
| in the air, woken or steady at Q (any rate above 0) | Q D = 0.0639 m³ | 1.428 m³ |
| in the air between a tick's release and its push, steady | Q (D − t): 0.0622 m³ at rate 1 | 1.411 m³ |
| steady at ten times | 0.639 m³ | 14.28 m³ |
| 20 ticks at 1, then four times: first water | tick 24 | — |
| 20 ticks at 1, 100 at 0, then 1: first water | tick 138; nothing lands or moves in the 100 | — |

**The two ends.** A wake fills the empty ring with Q D landing evenly over the next delay, the
baked answer's water in the air (ADR-0080's fourth decision), so a woken link carries Q from its
first tick; a retirement returns the lip's input to the solved discharge and the ring drains its
live water within one delay (the caller's input, nothing of the link's); a save drops what is in the
air, counted (`dropped_m3`), and a load fills it again. **A source that runs dry** pushes nothing
(a sum of 0 makes no entry), and the ring empties one delay after the lip's last water. **A far end
as high as the near one, or higher**, is no fall: `free_fall_delay_s` gives 0 for a drop that is not
positive, a link made with no delay is not `valid()`, and it refuses every sum, counted in
`refused_m3`; a drop under three critical depths is no free fall either (`is_free_fall`), and the
caller asks at load. A drop that shrinks at run time (a pool risen by a surge) is not followed: the
delay is fixed at load, the case the grounding's scene names as uncovered. **A negative lip sum**
(the critical edge passing water into the place above, which its outward ghost makes rare) is not
taken and is counted apart (`backflow_m3`), since a fall cannot run uphill.

**Many falls into one pool.** `add_foot_sources` adds the feet's rates in ascending id (a fall's
identity), never the list's order, so a pool fed by several links steps the same bytes however they
are listed: a cell's sum of three or more rates depends on the order of its additions, and a case
builds one that does. Each link is a ring of its own, so the links' order matters nowhere else.

**The foot's momentum** (2026-12-21). A push of volume V over a tick t from a lip w wide
leaves at the brink's speed v_b = (g q)^(1/3) / 0.715, q = V / (t w) (`brink_speed_m_per_s`: the
critical section's speed over Rouse's brink depth, [the grounding's](../experiments/live-falls-grounding.md#the-foot)),
so the entry carries V v_b beside V, splits it by the same share, and `land` gives the two together;
in the air nothing pushes along the flow. The water goes in as `Inputs::landing_m_per_s`, a term of
its own after the pool's source, so a sink under a fall takes the pool's water and not what is
landing (the card's order too), and `add_foot_momentum` turns the rest into
`Inputs::momentum_source_x_m2_per_s2` and `_y_`, added right after it and before friction, so the
water that lands is slowed with the pool's. A steady fall hands in q v_b a metre of lip, over the
density, whatever the world rate. It moves no water and no ledger: the `Ledger` has no momentum
account, since the walls and the bed exchange it freely.

**Exact over a deep pool, half the toe over a floor.** Every foot is given q v_b, whatever its depth.
On a flat floor the horizontal balance between the drop's wall and the run-out is
q v_b + g h_w²/2 = q²/h + g h²/2 (*derived*), h_w the water standing behind the foot. In a pool at
least `plunge_pool_depth_m` deep (Rand's sequent depth) the tailwater sets h_w in the fall and in the
step alike, and nothing is missing. On a floor, or in a shallower pool, the real floor turns the jet
and raises h_w to Rand's y_p; nothing in a height field turns a jet, so the step's h_w is only what
its own balance holds, the run-out leaves near critical, and about half the toe's force is lost. At
0.6 m³/s from a lip 2 m wide onto a floor 1 m below, 1.43 m/s where Rand's toe has 4.08. By default
the step does not ask which it has (`LiveFall::deep_foot` tells a caller), and the toe's branch below
is what asks; the numbers and the balance are [the grounding's](../experiments/live-falls-grounding.md#the-foot).
A link made with no lip width (a face's film) carries no momentum: not built.

**The toe's branch** (W377, 2026-12-24, off by default; `FootToe`, `add_foot_toe`)
gives a foot the push its turned jet would stand water behind it for, less what the water already
there gives the step: beside q v_b, **max(0, W − g h²/2)** a metre of lip over the density, h the live
depth one cell back up the fall. So the wall's push is counted once, whichever of the two gives it.
Below the depth h_s = √(2W/g) what leaves the foot is q v_b + W whatever h is, which is the toe's own
force; from h_s up it is the balance above, and nothing is added, to the bit. The two agree at h_s, and
the tailwater that holds h_s there is the toe's **sequent depth**, by the same balance, so a pool that
rises through it drowns the foot without a step and one that falls gives the toe back: one steady
state on each side, so no memory of which way it came. A tail under the sequent depth is swept off
downstream and the jump stands where the step puts it; nothing here draws or places one.
- **W is a setting** (`FootToe`), since Rand's fits part from one another below a d_c / H of about 0.08
  ([the grounding](../experiments/live-falls-grounding.md#the-toes-push-and-where-his-fits-part)).
  `jet`, the default, is W = 0 and the behaviour above it. `toe` is W = q²/y_1 + g y_1²/2 − q v_b with
  y_1 = 0.54 H (d_c/H)^1.275 (`toe_depth_m`), so the run-out is his toe at every drop. `pool` is
  W = g y_p²/2, y_p = H (d_c/H)^0.66, his water behind the nappe. Neither passes
  q √(2gH + 3 v_c²) − q v_b, the run-out at the speed of the fall's whole energy, H + 1.5 d_c.
  The fits are second-hand and their range is not known; the form chosen is applied at every d_c/H a
  free fall has, up to 1/3, with that energy its only limit: under about 0.08, an extrapolation.
- **H here is the wall**, the lip's bed over the foot's, a height of ground; the link's own drop is
  between levels and sets the delay.
- **The depth behind** (`foot_back_cells`, `foot_behind_m`): the first cell off the foot walking back up
  the fall's direction, found once, its surface over the foot's bed; the foot's own depth where that
  cell's bed stands over the foot's water, since a wall pushes back with what stands against it.
- **What it does not hold.** The law is a flume's, a sheet as wide as its floor: a narrow jet on a wide
  floor lets the water behind it out round its sides. The push is read from the tick's first depths
  and held over its sub-steps. The scheme's face behind the foot takes about a hundredth of the toe's
  force while a centimetre of water stands there (*derived*); once it has run off, nothing. The foot still makes no foam, though a jump past it feeds W193's loss as any does.
- **Where the water lands is unchanged**: the projectile's distance, on a floor as in a pool (the
  grounding says why not Rand's).

**A lip that is one run of a side.** A side given as runs (`Config::edge_runs`) keeps each run's
own net sum, `Solver::edge_run_out_m3(edge)`, cleared with the ledger; a lip between two banks reads
its own run. They are beside the `Ledger`, whose sums and size are what they were.

**The windows alone.** `FallWindows` is the ring without its water: the same arithmetic on the
windows' ends and spans, giving which entries land whole and what share of the next lands
(`FallPlan`). The card keeps the water and the host these, since the ticks' lengths are the host's
and the lip's sums never come back. A case drives the two side by side and lands the same bits.

**The chain's account.** With the reach above (surface s_u, its flux edge's net out e_u, its clamps'
round-off r_u), the link and the pool (s_p, its stage edge's out e_p, r_p), no water is made or
lost when s_u + store + s_p + e_u + e_p + refused + dropped + roundoff = initial_u + initial_p +
filled + backflow + r_u + r_p, to the rounding of the sums: the lip's sums are taken, refused or
counted as backflow, and what lands is the pool's source (its own ledger's `source_m3`, within the
step's rounding of a rate times its sub-steps).

**The foot's cases** (`tests/fall_foot_tests.cpp`, 2026-12-21) hold the momentum, a run's own sum and
the windows alone: a steady fall's q v_b a metre, one step over still water to the bit, a sink under
a fall that takes the pool's water and not the landing's, a closed pool's gain with no friction, and
what does not fit refused. **The two landings** are held side by side in one: the example above
settled in a strip with the drop's wall behind the foot, over 0.6 m of tailwater and over a bare
floor, the balance held within 1 % of the jet's force in both, the water behind the foot within 2 %
of the balance's 0.518 m in the pool, and on the floor under 0.6 of the toe's force and half its
speed. Measured at 0.125 m cells: 0.517 m behind the foot in the pool; on the floor 0.094 m behind
it and a run-out 0.206 m deep at 1.46 m/s, 0.516 of the toe's force. That is the default, `jet`.
**The toe's branch** is held beside it (W377, first run 2026-12-24): the same strip with it on runs out within
5 % of the toe's depth and speed and 3 % of its force over the floor and under 0.3 m of tailwater,
and stands where the jet's does under 0.52 and 0.6 m; a tail taken from 0.3 to 0.6 m and back finds
the first state again; each form's push against its own fit written out apart; the law swept over
801 depths on three falls and both forms, continuous and the wall's push counted once at each; no
form over a d_c / H from 0.001 to 1/3 leaving with more than the fall's energy; the default adding nothing to the bit, and what misfits refused.
Measured at 0.25 and 0.125 m cells: 0.0735 m deep at 4.08 m/s over the floor and under 0.3 m alike,
the toe's force to 1e-5 of itself, the water behind the foot run off to under 0.05 mm; 0.428 and
0.517 m behind it under 0.52 and 0.6 m, the jet's to a micrometre.

**The cases** (`tests/fall_link_tests.cpp`, eleven, first run 2026-12-17; each bound's derivation is beside
it): the table's first water, ticks and shares; a rate changed in flight and a rate of 0, every tick
held to the case's own account from absolute state time; every piece exact by two-sum; a tick
longer than the delay; a full ring; a wake and a save; what is no fall; the feet by id over every
order of three; the same bytes twice, MSVC's number pinned for the Linux compilers; and **the two
falls between two stepped places**: a 16 m reach at 2e-4 started on its drawdown with the critical
edge at the lip, a pool 6 m long with a stage edge beyond, the foot the column at the projectile's
distance; woken, then stepped until the reach's volume moves by under a thousandth of Q in a second
(τ = S / 1.5 Q, a ceiling of 7.3 τ that fails the case), then 10 s in which the lip is held to what
the flux edge put in and what landed to what the link took, within that thousandth, and the lip's
discharge to the critical relation within 7.6 % (the edge's own law, which holds with no link),
20 s dry, 20 s at ten times, 3 s at four times the rate, 60 ticks at 0 (both places' hashes
and the ring unchanged), 5 s at half, a save and a load, 2 s more. Held: every tick's landed water
within 1e-10 of the largest sum, the chain's account within 18 ulps a tick of the water involved,
no merge, no late water, and the pool's sources within 24 ulps a tick of what landed; the full
ring's account to second-order rounding, and a merge's rounding to the bit.
Measured at the first run (2026-12-17, `msvc-debug`): the forest stream settled after 78 s (τ 37 s,
ceiling 274 s) and the tall fall after 23 s (τ 11 s, ceiling 85 s); over the window the lip passed
1.00075 m³ against the 1 m³ the flux edge put in and 10.0047 against 10 (0.75 and 0.47 of the
thousandth allowed: the forest stream's is the nearer); the lip's q against the critical relation
−0.65 % and −0.05 %; the chain's account −5.0e-13 of 118.8 m³ and 1.2e-12 of 933.4 m³; the largest
per-tick difference in what landed 2.6e-14 m³ of sums up to 0.064 m³ and 1.4e-13 of 1.43 m³; no
merge and no late water in either; 5.6 s and 4.2 s, the nine others under 2 ms each. The pinned hash
is MSVC 19.51's, and Clang 18 (`linux-clang-debug`) and GCC 13 (`linux-gcc-release`) reproduce it.
**Cost.** Nothing until a caller makes a link: no frame reads the reference. A release walks the
entries in the air, at most floor(60 D / r) + 2 a fall a tick, and a push writes one; the card's
half is where a cost will be measured.
## Determinism

`k_determinism` is `hashed`: a step is a function of the state's bytes, the inputs' bytes and Δt.
Only `+ − × ÷` and `sqrt` decide anything, the friction's cube root and the decay's factor are
`core/math/deterministic.h`'s `exp` and `log`, the step's length is a maximum (the same in any
order), each face's flux is computed once, and every sum over cells is taken per row and then in row
order, so the same inputs give the same bytes at any thread count; the tree compiles with
contraction off ([ADR-0035](../adr/0035-no-floating-point-contraction.md)), so they are the same
bytes on MSVC, GCC and Clang. `state_hash()` is FNV-1a over the state's arrays; the two cases above
hold it at one and four threads and against MSVC's number on the Linux compilers.

**What a single-precision step on a card would have to change to give the same bytes on every
device.** IEEE 754 makes `+`, `−`, `×`, `÷` and `sqrt` correctly rounded, which is why this step
needs nothing else; Vulkan's SPIR-V precision rules keep only the first three: `+`, `−` and `×` of
32-bit floats are correctly rounded, while division and the square root are allowed an error of a
few ulp (and `exp`, `log` and `pow` more), so two drivers may round them differently. A `float` step
that is to be the same bytes on every card would therefore have to:

- replace **every division** — the velocities hu/h, the flux's 1/(a⁺ − a⁻), a carried quantity's
  concentration, the step's length, Δt/Δx, the friction's denominator — by a reciprocal built from
  `+ − ×` alone (a seed from the float's bits by integer operations, then a fixed number of Newton
  steps), or by multiplications by constants precomputed on the CPU;
- replace the **square roots** — the celerities √(g h), the speed, the ground's root — the same way
  (a bit-pattern seed and fixed Newton steps for 1/√x, then a multiplication);
- replace the **cube root and the decay's `exp`** by fixed polynomials in `+ − ×` over a range
  reduction done with integer operations, as `core/math/deterministic.h` does in `double`;
- forbid **contraction**: a SPIR-V compiler may fuse `a × b + c` unless the result is decorated
  `NoContraction` (slangc's `-fp-mode precise`; the keyword `precise` alone marks nothing), so every
  arithmetic the bytes depend on carries it;
- fix **denormals** and **the order of every sum**: flushing a denormal to zero is a device's choice
  unless the float-controls feature that preserves it is required, and a reduction must stay in a
  fixed order (no atomics in a sum), as the rows' sums here are.

The maximum that sets the step's length and the comparisons and branches on h are exact on every
device and need nothing.

**The port some of the foam's bounds were first tried on** (W193, 2026-12-22). The foam was written
before it could be compiled, and an earlier form of it, without the gate, was tried on a one-row port
of the step to another language's doubles. The port is held to this step by one number only, the
pinned bytes of Stoker's case at 800 cells, which carries nothing. Its foam's bytes are this one's too:
built with the gate answering true everywhere and the share at the 0.4 it then had, the step gave the
port's hash, the number the case names (MSVC, 2026-12-23). **The foam's pin is still owed**: the case
prints it, and it is held on the other toolchains before it is filled in.

## Not yet built

- **What the foam still lacks** (W193): anything that draws it, the closed forms it replaces switched
  off, and a comparison of the air it makes with the air a jump is measured to take in (the grounding
  page says what was not reached). **A standing jump is dark** until ADR-0091's term is asked for. And
  **a fall's foot makes no foam at all**: a link sets its water down in the pool after the transport,
  so the plunge's energy never passes the scheme's loss, which is all the foam is fed by ("The foot").

- **An edge that makes waves**: the surf row will need an edge that generates an incoming wave train
  and lets reflected waves leave through it (a generating-absorbing boundary); the baked edges (W251)
  take a discharge or a level and keep the outgoing characteristic, which passes a long wave out but
  generates none.
- A second-order form (in space, with a limiter, and in time), and a reconstruction that keeps a
  moving steady state across a bed step ("The hollow").
- **The bumps held to their closed forms**: built and reported since 2026-11-26 ("Moving water over a
  bed that steps"), not held until a reconstruction keeps moving steady states (W199).
- The ground's store draining and drying between wettings, and a water table for gaining reaches.
- A law for the carried quantities' exchange with the bed (W178's): the hook is in, the law is not.
- **A fall as a link, what is left** (W255): a face's film's momentum at its toe; the toe's branch
  on by default, so that a jet on a shallow floor runs out at its speed without being asked (W377); a
  drop that shrinks as its pool rises; lips opened at run time where water first crosses a brink
  (ADR-0084).

## Testing

`tools/dev.ps1 test -Filter '^water_state' -NoDriver`; the hollow at W176's cell runs only in an
optimised build (`msvc-release`, the release containers), the rest everywhere. Benchmarks:
`tools/dev.ps1 bench -Filter 'water_state.*'`: one step of a 64², 256² and 512² grid (a lake with dry islands and a dam's break across it, Manning's n 0.03) on one thread. **Measured 2026-11-25, `msvc-release`, a busy machine** (the harness waited 60 s for quiet and went on: other processes used 48 % of the CPU, the GPU lock held by another session's flights), so the numbers are upper bounds on the cost: a median of 0.637 ms, 7.76 ms and 33.2 ms a step, **6.4, 8.4 and 7.9 million cells a second**. At about 190 bytes a cell read and written a step that is 1.5 GB/s, far under a core's bandwidth: the reference is bound by its arithmetic (a flux has two square roots and five divisions), as a reference may be.

## Sources, and how far each was read

Read on 2026-11-25 through the fetch tool, as HTML renderings; equations only were taken, no text.

| source | what is taken | read | licence |
|---|---|---|---|
| Audusse, Bouchut, Bristeau, Sainte-Marie (2016), *Math. Comp.* 85, arXiv 1409.3825 | the hydrostatic reconstruction: (3.1) the update, (3.2) the two sides' fluxes and their corrections, (3.3) the reconstructed states, (3.4) the depths, (3.5) the face's bed | read (ar5iv rendering, the scheme's section) | arXiv's; not shown on the rendering, nothing copied but the equations |
| Audusse, Bouchut, Bristeau, Klein, Perthame (2004), *SIAM J. Sci. Comput.* 25, 2050–2065 | the scheme's origin and its positivity under the homogeneous solver's step condition | through the 2016 paper and the search engine's summary of the abstract; the paper itself not reached as text | not read |
| Bollermann, Chen, Kurganov, Noelle (2014), arXiv 1412.3580 | the central-upwind flux (2.8), the one-sided speeds (2.13)–(2.14), the step condition (2.15), ε = 10⁻⁹ | read (ar5iv rendering) | arXiv's; not shown on the rendering |
| Delestre et al., SWASHES, arXiv 1110.0288 | Stoker's (§4.1.1) and Ritter's (§4.1.2) solutions and their parameters, Thacker's planar surface in a paraboloid (§4.2.2) | read (ar5iv rendering, those sections) | the paper's text arXiv's; its code is CeCILL-V2 and was **not** read or used |
| Manning's law, critical depth and the gradually varied flow equation (W251's cases) | h_n = (q n / √S)^(3/5) for a wide channel, h_c = (q²/g)^(1/3) and E_c = 3/2 h_c, the M2 drawdown dx/dh = (1 − Fr²)/(S₀ − S_f) | not read anew on 2026-12-03: the standard forms, *derived* here from Manning's law (already the step's friction) and the specific energy, and named after Chow, *Open-Channel Hydraulics* (1959), ch. 3, 5 and 9, where they are set out; the boundary conditions are *derived* from the Riemann invariants above | no text taken |
| Green and Ampt (1911), Bélanger's jump, Rawls et al. (1993) | the infiltration rate, the jump's head loss, the soils' K and ψ | through the grounding page (§3, §4), which read them in the encyclopaedia's articles and TxDOT's manual | as the grounding page records |
| Sun, Xing (2023), arXiv 2308.09265 | the artifact at a discontinuous bed: numerical viscosity, not shrinking under refinement, wrong convergence for subsonic flow | abstract | arXiv's non-exclusive distribution licence |
| Berthon, Michel-Dansac (2025), arXiv 2501.03975 | a fully well-balanced extension of the hydrostatic reconstruction, named as the candidate; for W199's cases (2026-11-26) the facts of §6.2.1–6.2.2: the beds, starts, edges, run lengths, g, the error measure and the printed errors of Tables 3, 4, 6–8 | abstract; §6 through a note of the arXiv HTML's own markup taken on 2026-11-26, numbers only | CC BY-NC-ND 4.0: numbers and facts, no text |
| SWASHES §3.1 (Delestre et al., arXiv 1110.0288) | the bumps' cases, as the paper above runs them; g 9.81; the cubics' signs, which agree with the form re-derived here from Bernoulli's head | §3.1 through a note of two fetches of the ar5iv rendering, 2026-11-26 | the paper's text arXiv's |
| W176's specification of the hollow | the geometry, the closed form at the crest, the bounds, the settling time | the roadmap row's own page section | the engine's |

## The design: a state in a world

(2026-11-25, roadmap W173; the decision is [ADR-0080](../adr/0080-water-carries-a-state.md), accepted 2026-11-26 with the owner's nine decisions each as recommended; the sources are [water-state-grounding](../experiments/water-state-grounding.md). This section is the shape the stages build towards. What this module holds today is the reference alone, described above; nothing below is built until its stage's row says so, and a figure marked *derived* is this page's arithmetic from read numbers, to be replaced by a measurement.)

### What a cell holds

| quantity | unit | changes | in the reference | on the card, the first form |
|---|---|---|---|---|
| depth h | m | every step | double | 32-bit float |
| momentum hu, hv | m²/s | every step | double | two 32-bit floats |
| the ground's store | m of water held | on the store's clock | double | 32-bit float |
| carried scalars (the foam first; suspended sediment next) | amount per area, as the reference carries them | every step | double each | 32-bit float each, one to start |
| the bed's mobile layer, a working copy | m over the built ground | on the bed's clock | double | 32-bit float |
| the built ground's height | m from the domain's datum | only by an edit of the ground (W183) | double | 32-bit float |
| the bed's roughness | s m^(−1/3) | when the bed's form does | double | 32-bit float |
| the soil's class | an index | never | per cell | 8 bits |

**Single precision throughout in the first form** (ADR-0080, decision 3): 28 bytes a cell that change (with one carried scalar and the compensated sum's remainder), about 12 that do not, and 16 for what a step gives out (the speed, the two components of the stress at the bed, the dissipation); a step that reads one copy of the changing state and writes another holds two, so **about 84 bytes a cell on the card** (*derived*; the step W175 measured moves 32 of them). Smaller number types are a shortcut, and two of them are known not to work as they stand: a loam's take in one sixtieth of a second at its saturated K is 6 × 10⁻⁸ m ([grounding §3](../experiments/water-state-grounding.md#3-the-ground-takes-water-until-it-is-saturated), 13.2 mm/h; half that at the effective K), under the last bit of a 16-bit field over any useful range and under the last bit of a single-precision depth of one metre (1.2 × 10⁻⁷ m), so a naive step takes the wrong amount from the water (W175 measured 3.3 % too little just under a metre of depth; by the same arithmetic it is nearly double between one and two metres and nothing at all below two). The ground's take and the bed's change therefore go through a compensated sum, which costs a plane of the state; a coarser clock alone was measured to help only when sixty-four times coarser, and then in lumps; W175 holds "a pond over loam loses what the store gains" and "a bed that moves slowly moves" as cases before anything leans on either.

The surface a cell draws and balances is its depth plus its bed, and **the bed is a height from one datum for the whole domain**, so that a lake at rest stays at rest in single precision wherever in the world the domain stands and across every seam inside it; whether it does is the first thing W175 measures.

### Domains and tiles

**A domain is where a scene says water may have a state**: a pond's hollow, a reach of a stream with its banks, a beach's surf zone out to where the water is shallow against the wavelength, a place an author expects a dam. It is the scene's data. It names its cell size, one of four classes a factor of two apart (**0.25 m** for a stream's reach, **0.5 m** for a pool and a surf zone, **1 m and 2 m** for open water), and whether it is persistent.

**A tile is 64 cells a side** (16 m, 32 m, 64 m or 128 m by class), aligned to the world's 64 m cell grid, with positions local to the domain (ADR-0053). It is the unit that is allocated, wakes, sleeps and is counted, and a domain allocates only the tiles its footprint touches, so a narrow corridor does not pay for the square round it. At 84 bytes a cell a tile is 0.34 MB (*derived*). For scale, counted in tiles (*derived*):

| domain | class | tiles | cells | memory |
|---|---|---|---|---|
| a pond 100 m across | 0.5 m | 16 to 25 | 66,000 to 102,000 | 5.5 to 8.6 MB |
| a stream's corridor 10 m wide, 1 km long | 0.25 m | 63 along an axis to about 140 on a diagonal | 258,000 to 573,000 | 22 to 48 MB |
| a lake 500 m square | 1 m | 64 to 81 | 262,000 to 332,000 | 22 to 28 MB |
| a kilometre of beach, a 200 m surf zone | 0.5 m | 224 to 264 | 918,000 to 1,081,000 | 77 to 91 MB |

Memory is not what limits a domain on any card the engine runs on; the step's time and the moving surface's are.

**The edge of a domain is a seam with the far field, and water is counted across it.** Where a stream enters, the baked discharge is the inflow; where it leaves, what crosses is what the far field continues with; along a dry edge nothing crosses, and water that reaches a dry edge is reported, not lost. The difference between what a domain passed on and what the baked answer assumed is kept in a **ledger for that link**. The baked far field is steady and cannot take a transient, so the ledger's balance is spent in one place only: as a correction to the inflow of the next tile that wakes downstream on the same link, released over a stated time. Until then it is a count that says how much the picture and the books differ, and it is reported; it is never silently dropped. Two cases the ledger does not cover are stated here so that W194 answers them: a closed basin (a pond, a dam's lake) has no downstream link, so a difference in its stored volume stays with the tile and is never spent; and a lasting change of forcing (a source's rate changed, a body lodged in the flow) is, like a dam a player built, a change the bake does not know, so such a tile never settles to the baked answer and falls under ADR-0080's eighth decision for the owner. The bed has the same seam (W178's grounding): a baked river's bed is in transport equilibrium, not at rest, so a domain whose bed may move is fed the baked transport at its inlet and hands the excess back at its outlet, or it scours from its own edge.

### Level of detail

In the order the stages build it: **one domain, tiled from the start, at one cell size**; then **whole tiles asleep or awake** by need and by the observers' distance ([ADR-0010](../adr/0010-deterministic-sim-and-lod-contract.md)), a sleeping tile drawing its baked answer; then **nested tiles two to one**, a far tile at twice the cell, the coarse face receiving exactly the sum of what its fine faces sent over all of the fine side's sub-steps (written in the reference with one sub-step length for both, W195, [water-nested-tiles](../experiments/water-nested-tiles.md)); and beyond every tile the baked far field. A tile retires when its state has settled to the baked answer within the bound W176's check states; an unsettled tile retires only beyond every observer's range (by distance with hysteresis, never a view frustum), its difference going to the ledger. Stepping far tiles less often and the cheaper waves where they are provably enough ([grounding §1](../experiments/water-state-grounding.md#what-hydrology-uses-instead-three-cheaper-waves)) are shortcuts and come after, each with its switch.

**Steep ground stays baked.** What was read: a uniform flow on Manning friction breaks into roll waves past a Froude number of 1.5, which is physics a solver should show and cannot hold still; the wet and dry schemes read were tested on gentle slopes only (about 0.05); and a decimetre grid resolves neither a step's jet nor its clasts. What was not read: the slope at which the hydrostatic assumption itself fails (two sources reached only as search summaries, so no number is used here; one read on 2026-12-01 as far as its abstract, with a second paper's, under "The mixed tier" below). So the rule is by the steady solve's own classing of reaches: a step-pool or cascade reach keeps its reach-averaged answer, and its steps enter a live pool below them as sources of momentum, air and foam. The pools, the confluences, the water behind a dam and the shore are where the state runs.

### Tiers

| tier | what runs | what it costs a scene with no tile awake |
|---|---|---|
| baked | the steady solve and the closed forms, as today | nothing: no pass, no pool, no branch |
| mixed | baked everywhere; the state in tiles something woke (an event, a changed source, an observer near a marked domain), started from the baked answer and retired to it | nothing until a tile wakes |
| live | the state in every declared domain within the observers' range | the awake tiles' step and surface |

The tier is the game's setting; the cell classes, the range in tiles and the count of carried scalars scale it to a card. No part of the design assumes ray tracing or mesh shaders, and a host with no device runs baked.

### The clocks, and what a tick costs

The state advances with the simulation's ticks on **the world clock** (ADR-0056, ADR-0010). A tick is cut into the sub-steps the reference's own rule asks, Δt ≤ 0.45 Δx / (max(|u| + c) + max(|v| + c)), so the two can be compared step for step. By that rule (*derived*; c = √(g h)): a stream 5 cm deep at 1 m/s on 0.25 m cells may step 47 ms, a still pool a metre deep on 0.5 m cells 36 ms, a surf zone 3 m deep at 2 m/s on 0.5 m cells 17.5 ms, the same zone out to 10 m of water 11 ms, and a 2 m fall's foot on 0.25 m cells 14.6 ms. So **a stream and a pool take one sub-step a 60 Hz tick, a surf zone one or two, and deep or fast water more**. The count is one for a whole domain, taken from the fastest speed over all its awake tiles by a reduction in a fixed order (as the reference takes its maxima over its whole grid, so two tiles of one size never step a seam at different counts), and it is reported; a tick's cost is cells × sub-steps × the world's rate and **follows the water**, which is the truth of an explicit step. A ceiling on the count is a shortcut, not part of the first form. Whether the count may be taken from the tick before (a read-back is a tick late) is W191's to show against the reference.

The tide at a surf zone's seaward edge is a level by the sky's hour and the date. What is slow (a seasonal inflow, the water table and the store's deep drying, a shore's section) is **given at a calendar date** and never integrated through a gap (W187); a calendar jump restarts every awake tile from the steady answer for the new date.

### What drawing reads

Inside an awake tile the surface is no longer a mesh built at load. Three things change, in the stages' order. **The surface's heights**: a regular grid over the tile whose vertices take the state's level each tick in the deformed-vertex pool, drawn with bounds taken from the tile's own range of levels (a rest pose's cluster bounds and errors would be wrong for a surface that heaves) and with a level of detail the rasterizers and the ray chain already understand: the grid built as a cluster hierarchy whose every level carries an error set from its spacing (a flat rest pose would otherwise simplify to nothing), the cull pass's bounds padded by the tile's range of levels; the traced structures are built from the same positions, as every deforming mesh's are. **The shore** stays where it is drawn today, per pixel, where the level meets the bed: the resolve reads the tile's bed and level in place of the load-time depth map, so the waterline is not the grid's sawtooth. **The foam** is the carried scalar in place of the closed forms, under the same lace. Which of today's closed forms each stage switches off inside a tile is [the grounding page's table](../experiments/water-state-grounding.md#which-of-todays-closed-forms-become-consequences-and-which-stay); outside a tile every one of them stands.

The game's question about the water at a point keeps its guarantee (the same bits on every toolchain): it answers from the baked answer, and from a state only where that state is `hashed` (ADR-0080, decision 11 and the owner's decision 1).

### The budget

**Measured for the step alone, on one card** (W175, 2026-11-26), and set from measurements, not before them. The target is the frame the engine is judged on: 3840 × 2160 with traced visibility and shadows. Four lines are the state's: **the step** (cells × sub-steps × rate); **the surface** (the pool's stage over the awake tiles' vertices); **the traced structures** (an awake tile's surface is rebuilt or refitted every tick); **the resolve's reads** (the tile's bed, level and foam in place of the depth map). For the step alone W175 measured, on the RTX 5090 beside other work (so an upper bound), 0.098 to 0.106 ms a sub-step at 2,048² cells, which is 0.023 to 0.025 ms for a million cells, for a lake, a stream's reach and a beach with friction and no sources, and one sub-step a tick at 0.5 m cells for those three states. That is about an eighth of what this page had estimated from a 2010 card's published figure. It is the cost of depth and momenta only: it does not yet include writing the stress at the bed, the dissipation or a carried scalar, the ground's take, or a source; the older card is not measured; and the surface, the traced structures and the resolve's reads are not measured at all.

**By card** (proposed; W175's figure says that for depth and momenta the step is not what bounds the fastest class, so these ceilings wait on the full state's, the surface's and the structures' cost): the fastest class runs up to two million live cells (about 170 MB); the middle class half a million; the oldest cards the engine is tested on run baked, with up to a hundred thousand live cells where a scene asks. Each is a ceiling the load checks against the scene's declared tiles.

### First results (W175 and W184, 2026-11-26)

(Each row's result was read independently before it was merged.)

- **The step is cheap on the fastest card** (the budget, above), **and it is the same step as far as its cases reach**: on the dam breaks the card and the reference differ by about 1e-7 m in L1, a thousandth of the stated bound; the slope in two dimensions is compared cell by cell with all four edges open; and an independent reading of the shader against the reference's source found the same operations. Not yet shown: a cell-by-cell difference in two dimensions that is held and not only reported, and any second device.
- **A lake at rest needs the datum.** In single precision, with world heights near 2,000 m and no datum, every wet cell of a small lake moved (2,592 of 3,072 cells); with the bed as a height from the grid's own datum an exact lake did not move at all and an inexact one drifted by 6e-8 m. One datum for a domain is a requirement of the first form, not a nicety.
- **A slow exchange needs its own arithmetic.** A loam's saturated K taken from a pond a metre deep came out 3.3 % short with the plain step, no better on a clock eight times coarser, 0.4 % short applied every 64 steps, and 0.001 % short with a compensated sum that costs 8 bytes a cell. The compensated sum is the first form's, and it adds a plane to the state.
- **The same bytes on every device are not free, and not yet shown.** A step built from addition, subtraction and multiplication alone cost 17 to 59 % more than the native one on the one card measured, and no second device has been compared. The shader is also compiled with contraction forbidden by a flag (`-fp-mode precise`), because the shading language's `precise` keyword was found to mark nothing when the compiler in use (Slang 2026.17.1) writes SPIR-V directly; other shaders in the tree that rely on the keyword are in the same position, which is a finding for their own rows. ADR-0080's first decision for the owner stands as recommended until a second device is measured.
- **The reference does not yet hold a lake's level over a lip the bed steps up to.** Where the bed rises between two cells by a fraction of the depth or more, the hydrostatic reconstruction carries too little of the discharge through the face and the level upstream stands too high: 38 and 48 % above the crest's critical energy at the two discharges of the hollow W176 first specified, with its half-metre wall, the same at twice the cell where that was measured and, by the derivation, independent of the cell. The mechanism is on the reference's sections above; the published account of it was read only as far as its abstract. So the reference is trusted today for conservation, a lake at rest, dam breaks and bores, the ground's take and its bytes, and **not** for a dam's lip, a weir, a ledge in a stream, or thin water over terrain sampled coarser than its relief; a foam fed by dissipation would also light up wrongly there, which a source taken from a resolved jump would not. The scheme needs a reconstruction that keeps moving water steady before W176's tie is built or W192's dam is judged: that is row W199.
### The stages

| row | stage | needs |
|---|---|---|
| W184 | the full equations on the CPU, the reference | — |
| W175 | the step on the card, held to the reference and measured | W184 |
| W176 | the check that a settled state stands where the steady solve says | W184 |
| W191 | the state in a running scene: one domain, tiled from the start, one cell size; sources and events on the world clock; advanced by ticks; pools on first use; absent free | W184, W175 |
| W192 | drawing reads the state: the surface, the shore per pixel, the traced structures; a pond that fills and a dam that spills, judged standing alone | W191, W199 |
| W193 | the foam as a consequence: fed by the energy lost at a bore or a jump, carried, fading; a stream's white and a wave's the same (its source, gate and decay here and on the card written 2026-12-22: "A front, and the foam it makes"; drawn by nothing yet) | W192 |
| W194 | the tiers: baked, live and mixed as the game's setting; waking by observers and retiring; the ledger at the seam; what a save carries (designed 2026-12-01, below; built by W251 to W254) | W192, W176 |
| W195 | tiles by distance and nested two to one, the range and the memory by card, the state's lines in the frame budgets | W194 |
| W196 | the surf: a corridor driven at an edge that generates the train and lets the reflected one leave (an edge the reference gains first), breaking as bores, the swash as a front | W193, W195 |
| W197 | the ground's store drawn: wet ground as a consequence, a losing reach | W192 |
| W198 | the first shortcuts, one switch each, each judged by the owner's eye | W195, T232 |
| W199 | the reference holds moving water over a bed that steps between cells, and gains second order | W184 |

The bed (W178 to W180) attaches at W191 through the bed as an input, the stress and the wave's measure as outputs and a carried scalar with its exchange; bodies (W181) and plants (W182) at W192; the layered ground (W183) owns the mobile layer; the calendar (W187) is read from W194 on.

### The mixed tier, held to one forest stream (W194)

(2026-12-01, roadmap W194: designed, nothing built. The choices that were the owner's are in [ADR-0083](../adr/0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md), each with what it costs and a recommendation, accepted by the owner on 2026-12-02 as recommended, with the one possible exception they named, that waterfalls be live as well, which W256 designs and a later record decides; what follows is the design as recommended, so as decided, and the rows that build it are W251 to W254, in that order. Every rule below is checked against one stream, the one the forest proof of concept named as the one that suits (its need 189 (d)), and where the design cannot serve that stream it says so. A figure marked *derived* is this section's arithmetic from read or measured numbers.)

**The stream.** As the proof of concept gives it: 3.5 m wide, 0.2 to 0.5 m deep, 0.10 m³/s, Froude number 0.1, a pool spilling towards it; its bed carved in the drawn ground to the millimetre, its banks (the median of all 539 channels) 0.21 m over the level; today it can go live only cut at the scene's one domain's edges and refilled by source rectangles, losing its ripples, white water, wet banks and wading inside the domain. Its slope is not given, so it is *derived* here: the mean speed Q / (w h) is 0.143 m/s at 0.2 m and 0.057 m/s at 0.5 m, the Froude number V / √(g h) 0.10 and 0.026 (the account's 0.1 is the shallow end), and Manning's friction slope (n V / R^(2/3))², R the section's hydraulic radius, with the n of 0.03 to 0.05 the engine's channels read, is **1.0 × 10⁻⁵ to 5.0 × 10⁻⁴**: a pool-riffle or dune-ripple reach in the classes the steady solve uses ([channels](../experiments/channels.md#reaches): pool-riffle under 0.015), two orders of magnitude flatter than the 10 % that 86 % of the forest's stations pass. At 0.5 m depth the slope is so small that the reach is more likely held up by what lies below it (the pool's backwater) than flowing uniform, which the edge rules below allow for.

| | the forest stream | what it sets |
|---|---|---|
| width, depth | 3.5 m; 0.2 to 0.5 m | 14 cells across at 0.25 m (the stream class) |
| discharge, speed | 0.10 m³/s; 0.057 to 0.143 m/s (*derived*) | the inflow edge's flux, 0.0286 m²/s a metre of width |
| Froude number | 0.026 to 0.10 (*derived*; the account: 0.1) | subcritical: one condition at each end (below) |
| slope | 1.0 × 10⁻⁵ to 5.0 × 10⁻⁴ (*derived*, Manning, n 0.03 to 0.05) | far inside every slope limit read (below) |
| the step | Δt ≤ 25 ms at 0.5 m deep, 38 ms at 0.2 m (*derived*, this page's rule at 0.25 m cells) | one sub-step a 60 Hz tick |
| a gravity wave across a 16 m tile | 7 to 13 s (*derived*, 16 m over c ∓ u) | how long a tile takes to settle, at least |
| critical depth at a brink | 0.044 m (*derived*, (q² / g)^(1/3)) | the edge where a live reach drops onto a steep baked one |

**Where steep stops being live: the question ADR-0080 left open.** ADR-0080's fourth decision for the owner keeps steep streams baked with live pools and fixed no slope, because the slope at which the equations' hydrostatic assumption fails had been reached only through search summaries. Read on 2026-12-01, as far as two abstracts (table at the end of this section): the conventional two-dimensional equations are derived for bed slopes under about **10 %**, and on idealised steep catchments they give shallower water, faster flow and shorter response than a steep-slope form by amounts that become **substantial past about 20°** (Costabile and Maranzoni 2026, the abstract); the steep-slope form measures depth vertically, takes the flow parallel to the bed with a pressure linear along the vertical and no curvature, and reduces to the conventional equations on small slopes (Maranzoni and Tomirotti 2022, the abstract, which gives no number). Costabile and Maranzoni's abstract also proposes a remedy for an existing solver: an analytically derived, slope-dependent adjustment to Manning's coefficient, anisotropic in two dimensions, so the solver itself is not modified; read no further than that, it is a candidate for the reaches between 0.03 and 0.10 (ADR-0083, "Revisit when"), not part of this design. The size of the error by slope is *derived* here and not read: with the flow parallel to a plane bed at angle θ, the bed-normal pressure under a vertical depth h is ρ g h cos²θ where the conventional form has ρ g h, and the gravity along the bed is g sin θ where the conventional form has g tan θ; so the pressure is over-stated by sin²θ, **0.09 % at a slope of 0.03, 1 % at 0.10, 12 % at 20°**, and the driving force by 1 − cos θ, 0.05 %, 0.5 % and 6 %. So the hydrostatic assumption is not what binds a reach between 3 and 10 %: there the grid binds first (a 0.25 m cell resolves neither a step's jet nor its clasts, which is ADR-0080's own reason) and the physics of roll waves past a Froude number of 1.5 ([grounding §1](../experiments/water-state-grounding.md#the-shallow-water-equations)). The rule below does not keep that out by itself: a reach just under 0.03, 0.3 m deep with n 0.03, still runs at a Froude number of about 1.5 by Manning (*derived*), which is why the edges further down have supercritical kinds. Hence the rule, ADR-0083's second decision as the owner took it: **a reach is live when the steady solve classes it pool-riffle, plane-bed or dune-ripple (slope under 0.03), never past the 0.10 the sources give for the equations themselves**, and a step-pool or cascade reach keeps its baked answer and enters a live pool below it as a source. The forest stream (at most 5 × 10⁻⁴, sin²θ 2.5 × 10⁻⁷) is live under every form of the rule. A curvature limit (a fall's lip, a step) is a separate, local failure of the same assumption; it is already handled by a fall staying baked and entering its pool as a source, and the source that treats it (Denlinger and O'Connell 2008) was not read.

**How a scene declares an area and a tier.** A scene's live block names **areas**, each a rectangle on the world's grid with its cell class and the highest tier its author allows (`Baked`, `Mixed` or `Live`); the game's own setting chooses the tier at run time and may lower it, never raise it, and a scene that says nothing stays baked (ADR-0080's sixth decision). Inside an area **the water is found, not named**: a channel's live reach is the run of its stations inside the area that the rule above lets live, and a body is claimed where its outline lies inside, by the same predicate the rule beside baked water asks ([water_live](water_live.md#beside-baked-water)), so a name in the block can never disagree with the picture. For the forest stream an author writes one rectangle round the stream and its pool and the tier `Mixed`, and nothing else. W252 (2026-12-07) made the block a list (`LiveWater` 3 with `Mixed`, `Scene` 16, the old shape read as a list of one): [water_live](water_live.md#a-mixed-area).

**How the stream's own stations start a live reach** (W252). A tile that wakes starts from the baked answer, so for a channel the one-dimensional answer at its stations is laid onto the tile's cells: the level along the line interpolated between the two stations a cell lies abeam of; the cell wet where `channel_at` puts it inside the wet reach and the level stands over its bed, its depth the level less the bed; and its momentum along the line's tangent, the station's discharge shared across the section by each wet cell's conveyance h^(5/3) / n (Manning's law per strip of the section), scaled so the section's sum is the station's discharge exactly. A body's start is its level over its outline, as `start_body` already floods it. The two-dimensional water then relaxes from the one-dimensional answer by gravity waves, 7 to 13 s a tile's crossing on the forest stream (*derived*); a tile's first checks fall inside that time and cannot retire it (below).

**What a live reach's two ends meet** (W251). One kind of edge serves a domain's ends and the seam between an awake and a sleeping tile: **a baked edge**, whose outside is the baked answer at that place. What it imposes follows from where the information travels (at u ± √(g h), [grounding §1](../experiments/water-state-grounding.md#the-shallow-water-equations)): a subcritical edge needs one condition from outside, a supercritical one two at an inflow and none at an outflow (*derived*). So:

| the baked answer at the edge | flowing in | flowing out |
|---|---|---|
| subcritical (Fr < 1) | **a flux edge**: the station's discharge, shared by conveyance over the edge's wet cells, with its momentum along the line | **a stage edge**: the station's level held in the ghost, what crosses counted |
| supercritical | the station's discharge and depth both | free: the ghost copies the cell (today's open edge), counted |
| a drop onto a steep baked reach | — | **a critical edge**: the ghost at critical depth over the brink, counted |
| a still body or a dry bank | a stage edge at the body's level; dry: an outflow-only edge (W229's) | the same |

Cell for cell: each of the edge's cells is asked the predicate the rule beside baked water asks; a cell inside the channel's wet reach takes the station's share, a cell on its dry bank is outflow-only (water that reaches it leaves, counted, and nothing comes in from nothing), so the edge carries exactly the water drawn there. **The forest stream** is subcritical at both ends: a flux edge of 0.10 m³/s at its upstream station and a stage edge at its downstream station's level, or a critical edge of 0.044 m where its live reach ends at the brink of a steep baked reach. The open edge copies the cell, which lets a subcritical stream's level float at its outflow and brings water in from nothing where the flow points inward (W229); the flux, stage, critical and outflow-only edges are the reference's first (ADR-0080's second decision: every form is held to the reference), then the card's. **Built 2026-12-03** ("Edges" and "The baked edges' cases", above): the forest stream's channel settles on Manning's normal depth within 0.025 mm between a flux and a stage edge, and on the drawdown to a 0.0439 m brink (h_c 0.0437) at a critical edge; the per-cell choice of kind along one side is not built ("Not yet built").

**What the ledger counts across each edge.** One sum an edge, on the card as in the reference (W228's): what crossed it, against what the baked answer assumed crossed it (the station's discharge times the time). At a flux edge the two are equal by construction; at a stage or critical edge the difference is the reach's change of storage against the baked answer, which is bounded by the retirement bound times the reach's wet area. For the forest stream that is at most 3.5 to 8.8 m³ for each 100 m of reach (350 m² at 10 to 25 mm, *derived*), 35 to 88 s of its flow. The balance is spent where water_state's design already says, as a correction to the inflow of the next tile that wakes downstream on the same link, released over a stated time, and otherwise reported; a closed basin keeps its own.

**What wakes a tile, and what retires it.** Inside an area the unit is the tile (64 cells a side, on the world's grid, its pages made when it first wakes). A tile wakes by **an observer of the simulation within range** (distance with hysteresis, ADR-0010; never the camera), by **an event that touches it** (a source changed, an edit), and **by need**: when an awake neighbour holds water over the baked answer by more than the bound within a margin of the seam, so that a front never stops at a line in sight (the owner's mark of 2026-11-29, W225). It retires when it has **settled**: every wet cell's level within the bound of the baked answer at two checks a gravity wave's crossing apart, or, unsettled, only beyond every observer's range. A tile of a reach whose far field an edit the bake does not know has made stale does neither until the background re-solve is adopted (ADR-0080's eighth decision for the owner; "What a save carries", below). **The bound is W176's form, carried to a stream**: |η_live − η_baked| ≤ max(0.05 E, 1 mm), with E the head the level answers to, over a crest the head above the sill (W176's) and in a stream the station's depth over its bed; a stream's discharge goes as its depth to the 5/3 under Manning, so 5 % of the depth is 8.3 % of the discharge, of the order of W176's 7.5 % over a crest (*derived*). For the forest stream that is **10 to 25 mm**, 5 to 12 % of the bank's median 0.21 m. **What decides "settled" and "by need" was the owner's choice** (ADR-0083's third): the card's state is `derived` (ADR-0080's eleventh decision); ADR-0081 already lets a settle decision be a read-back declared `derived` (its tenth decision), but forbids a read-back deciding a wake twice, in its fifth decision ("never from the render camera and never from a read-back") and its tenth ("No read-back decides which tiles are awake"), so only the wake by need supersedes anything, in the mixed tier since the acceptance, and the ADR names the clauses; the coarse `hashed` state that could decide instead runs only where a game asks for it. The owner took the recommendation, a read-back declared `derived`: each awake tile's largest difference from the baked answer and its seam rows' water reduced on the card every 30 ticks, labelled with tick T and applied at the fixed tick T + 30, so the bytes stay a function of the ticks unless a decision arrives late (counted, beside a dropped tick and a refused wake). Two numbers of the stream decide how this behaves: the first-order scheme's error over a sloping bed, by the page's own estimate q Δz / (h √(g h)), is 1.3 × 10⁻⁵ m a face at the stream's steepest (q 0.0286 m²/s, Δz 0.125 mm across a 0.25 m cell, h 0.2 m), up to 5 mm over 100 m if every face added, a fifth to a half of the bound. That is an **extrapolation**, not a figure: the estimate is stated for a bed that steps by a fraction of the depth or more ("What it can be trusted for", above), the stream's steps are 0.125 mm under 0.2 m, and the 400 faces' errors are summed as if they added. W251's straight channel at the stream's steepest slope measured it (2026-12-03, the reference, 0.25 m cells, S 5e-4): the settled level departs from Manning's normal depth by **0.082 mm at most** along 100 m, a hundredth of the bound (8.4 mm) and a sixtieth of the extrapolation, so on a channel of uniform slope the stream's settle check does not wait for W199's mend (a bed of uneven steps is not measured by it); and a front at up to 4 m/s (a dam break's tip over 0.4 m of water, 2√(g h), *derived*) crosses 4 m in the second between the check it is caught at and the wake, so the by-need margin is 16 cells at a world rate of 1 (times the rate, or the checks spaced in state time). The forest stream itself has no front: it wakes by its walker and retires by settling.

**What a live stream must draw before it replaces a baked one in sight** (R271's stages, W254). The baked stream is read by four things the live one does not yet give, each of which the account names as lost: **ripples** (the baked channel's pattern runs downstream at the solved speed; the live one's is R274's flow detail carried by the state's velocity), **white water** (baked by the solved Froude number; live, the carried foam of W193; the forest stream at Froude 0.1 has none on its run and some where the pool spills into it), **wet banks** (R273's thin water as wet ground, and W197's store), and **wading**. Wading is kept by the tier itself: in the mixed tier the baked channel stays in the walker's and a game module's water queries everywhere, since gameplay reads the baked answer (ADR-0080's first decision as the owner took it), and a settled tile differs from it by the bound; only the drawing is replaced. So the rule, ADR-0083's sixth decision, is that **a channel's reach is drawn live only once the ripples, the white water and the wet banks are built**; until then a mixed area keeps that reach baked, says so once at the load, and steps nothing there. A tile's surface is drawn as a grid body of its own (64² cells, inside the 256² a drawn body may hold), and the baked channel's sheet inside the area is cut at the tile lines at the load, an instance a tile, hidden while that tile is awake: no branch in the resolve, keyed on the instance.

**What a save carries.** ADR-0080's third decision as the owner took it: the events always; the ground's layers and store where a domain is persistent; depth and momentum only for a domain whose far field is stale. In the mixed tier nothing else: which tiles are awake is not saved (a load wakes them again from the baked answer by the same observers and events, the stream spinning up in a tile's crossing time), with the one exception the owner's eighth decision makes: where an edit the bake does not know (a dam a player built) has made a reach's far field stale, the baked answer is wrong there, so that reach's tiles neither settle against it nor retire to it; they stay awake, or frozen as they stand when no observer sees them, until the background re-solve is adopted at its fixed tick, the save carries their depth and momentum (the third decision's stale domain), and a load restores those tiles from the save rather than waking them from the baked answer; once the re-solve is adopted they settle and retire against the new answer like any other. The ledger's unspent balances are `derived` and dropped at a save, counted, since they are bounded by the retirement bound and spent only into the picture.

**What it costs, by tile awake.** From two flights of two different scenes, both on the RTX 5090, `msvc-debug`, offscreen at 3840 × 2160 ([water_live](water_live.md#a-domain-over-a-scenes-own-ground)); W192 has no figure of its own. **W211's**, a quiet flight (the harness's wait passed): a domain of 1,024² cells (256 tiles) over a 1,025-point terrain grid, the step's zone 0.078 ms a frame. **W212's**, a flight that did not pass the quiet wait (an upper bound): a domain of 256² cells (16 tiles) over a 513-point grid with its drawn body, the step 0.022 ms a frame, the pool's live stage 0.0054 ms, the rasterizer 0.031 ms more and **the resolve 0.35 ms more** than without the body. One sub-step a tick in both. A line through the two steps gives about **0.018 ms a frame fixed and 0.00023 ms a tile**, and the pool's one point **0.00034 ms a tile**: *estimates* joined across two scenes and two machine states, not a fit to one scene, which a flight of one scene at two sizes would replace. The resolve's 0.35 ms is the one measured cost of a drawn live body, and it already stands **over R271's budget of 0.32 ms** at 4K with water over 30 % of the frame, on a path whose share of the frame was not measured; so how a body's resolve cost scales with what it covers, and whether the forest stream fits the budget, are not known. The traced structures' rebuild is not measured. Memory is 44.1 bytes a cell on the card in today's form, **0.18 MB a tile**, and 84 bytes, 0.34 MB, in the full state of this page's table. **The forest stream**: a corridor of the 3.5 m water and its banks, about 8.5 m wide, touches 7 to 14 tiles a 100 m along a grid axis and about 20 on a diagonal; a walker's range of 64 m holds some 130 m of it, **9 to 26 tiles awake**, about 0.02 to 0.024 ms of step and 0.01 ms of pool a frame and 1.6 to 8.8 MB (*derived*). The 64 m is an **assumption**: no page or ADR sets the walker's range (W195 owns it). The count goes as the range, about 0.14 to 0.40 tiles a metre of it (*derived*: 4.5 to 13 tiles at 32 m, 18 to 51 at 128 m), and hysteresis adds the tiles of its band on both sides, so 9 to 26 is what a 64 m range alone wakes, before the band. Its cost past the step is its pixels' shading: the live water branch against the baked channel's it replaces, over a body's pixels; and under R273's design every ground pixel also checks each live body's rectangle, so with a grid body a tile that check grows with the tiles awake rather than with the pixels. Neither is measured, and the one measured drawn body is already over R271's budget (above). A scene with no area, or a baked tier, pays nothing (ADR-0080's tenth decision).

**Where this cannot serve the forest stream.**
- **Only a walker wakes it.** engine-view's one simulation observer is the walker's body in a walking session ([water_live](water_live.md#where-a-step-runs-in-a-frame)); a flying view, a flight and an offscreen run see the baked stream unless the scene authors a wake.
- **The live reach ends where the stream steepens.** 86 % of the forest's stations pass 10 %; the live reach runs only between its first and last stations under 0.03, and meets the baked reaches beyond through the edges above.
- **A seam shows the bound.** Where an awake tile meets a sleeping one, or a retired tile pops back to the baked answer, the level steps by up to 10 to 25 mm on this stream. Whether the eye finds that line is the owner's (ADR-0080: "Revisit when").
- **The pool's spill as foam** needs W193; on the run itself the stream is tranquil and the gate above is the ripples and the wet banks.
- **The two-dimensional water is not the one-dimensional answer**: a reach that settles where the stations' profile does not stand (a bend's superelevation, a pool's eddy) never retires while an observer is near, which is right and costs tiles.

**Sources** (read on 2026-12-01 through the fetch and search tools; abstracts only, numbers only, no text taken):

| source | what is taken | read | licence |
|---|---|---|---|
| Costabile, Maranzoni (2026), *Water Resources Research* 62(5), doi 10.1029/2025WR041653 | conventional 2-D equations derived for bed slopes under about 10 %; differences from a steep-slope form substantial past about 20°; the remedy it proposes, a slope-dependent, anisotropic adjustment to Manning's coefficient for an unmodified solver (named, not used) | the abstract, through the University of Parma's repository record; the publisher's page refused the fetch | the record states no licence and files none: numbers and facts only |
| Maranzoni, Tomirotti (2022), *Advances in Water Resources* 166, doi 10.1016/j.advwatres.2022.104255 | the steep-slope form: depth vertical, flow parallel to the bed, a pressure linear along the vertical, no curvature; reduces to the conventional equations on small slopes; no slope number | the abstract, through the same repository's record; the post-print (listed Creative Commons, version not stated) came back as unreadable bytes | numbers and facts only |
| Denlinger, O'Connell (2008), *J. Hydraulic Engineering* 134(11), 1590–1602 | — | **not read**: both USGS pages refused the fetch (403 and 503); a search summary says it tested a non-hydrostatic model at 31° and 0.3°, not used | — |
| the pressure and gravity on a slope (cos²θ, sin θ against tan θ) | the error by slope | *derived* here from the abstracts' assumptions, not read in a source | — |
| Montgomery and Buffington (1997), as [channels](../experiments/channels.md#reaches) pins it | the reach classes and their slopes | as that page records | as that page records |

### Falls live in the mixed tier (W256)

(2026-12-02, roadmap W256: designed, nothing built. The owner, accepting ADR-0083: "it would be nice to have waterfalls be live as well which would exceed the 10% slope ceiling". The sources, the arithmetic and the two cases are [live-falls-grounding](../experiments/live-falls-grounding.md); a figure marked *derived* is that page's. The owner chose on 2026-12-02 (below), recorded in [ADR-0084](../adr/0084-steep-water-falls-and-the-steep-slope-form.md), accepted.)

**What "live" means for a fall.** A baked fall is a lip-to-foot pair of the steady solve, and every part of it that depends on the water reads one number, **q at the lip**: the brink's 0.715 d_c, the speed it leaves at, where it lands, how thick it is on the way, where it breaks, the toe or the plunge it makes ([the grounding's first table](../experiments/live-falls-grounding.md#what-a-baked-fall-is-today-and-which-number-of-the-steady-solve-each-part-takes)). The drop, the face and the pool's depth are the ground's. So a live fall is one whose q at the lip is a function of the tick, and whose foot hands the pool what arrives.

**Does a live fall need the ceiling moved?** The accepted record leaves that to a later one, and the owner's words read the ceiling as covering falls; what follows is **this design's reading, put to the owner in choice 2**. By a property any scene's water can be measured for, never by what made it:
- **A free nappe** (d_c / H under about 0.5 and H ≥ 3 d_c): the water is in the air, the two-dimensional step never runs on the face, and the fall is a **link** between a live place above and one below. In this reading **the wish is met with no step past the ceiling**, wherever both ends are live places.
- **A face the water stays on** (a slide, a chute, a horsetail below the strike depth 3.91 d_c tan²θ): the film's depth and speed are Manning's on the face, a closed form of q, and the face is a link with a longer delay. The step would need a slope of 1.7 at 60°, past every form read; **the wish is met as a link, and not by running the step there**.
- **A step-pool or cascade reach** between live places (ADR-0083 keeps it baked, entering a live pool as a source of its solved discharge): a change travels down it as a flood wave, which a link's fixed delay does not hold. **Routing** carries it without the step: the live discharge at the reach's head routed down the baked stations by Muskingum-Cunge, celerity β V with β 5/3 to 5/2 from the stations' own rating, Hayami's diffusivity q / 2S₀, and the reach drawn by its baked channel at the routed discharge. On a line of the forest's kind (0.37, 21 l/s a metre) the wave takes 57 to 150 s a 100 m, and the method holds for changes slower than 4.5 to 6 s (Ponce, Li and Simons' diffusion criterion; *derived*). **This is live water on ground past the ceiling, though not the step**: ADR-0084 says whether routing is the "live reach" ADR-0083's consequences forbid there. **An inference, not a count**: since 86 % of the forest's stations pass 10 %, few of its falls should join two live places and most should sit inside such reaches, so without routing the wish would be met on few of them. The count that settles it comes before (b) is built on: a cooked scene's lip-to-foot pairs by the class of the reach each lip and each foot sit in.

**The lip** is ADR-0083's critical edge: the edge cell's specific energy passes at critical, q = √g (2E/3)^(3/2), and what crosses in a tick, summed over its sub-steps, is the fall's input. The drawdown is 3 to 4 d_c: under one 0.25 m cell on the forest stream, three to four cells on a tall fall; the hydrostatic step stands the water at d_c at the edge where the real brink stands at 0.715 d_c, so the last cells' level is over-stated by up to 0.285 d_c, **12 mm** and **64 mm** (*derived*). That is the forest stream's whole retirement bound, so the settle check leaves out 4 d_c behind a critical edge; the drawn brink's 0.715 d_c is the picture's to draw down (S98's), not the edge's case, which holds critical depth as ADR-0083's fourth decision says. The brink re-forms in 0.19 to 0.43 s (11 to 26 ticks), against the 7 to 13 s a pool behind it takes to change, so the steady relation holds there; a dam-break front breaks it for a second and the edge's count stays exact.

**The link.** A free nappe from a level lip falls in **√(2H/g) whatever the discharge**, so its delay is a length of **state time** fixed at load, never a count of ticks: a tick carries 1/60 s times the world rate and none at a rate of 0 (ADR-0081). That is 38 ticks over the forest stream's 2 m drop and 86 for a 10 m fall at a world rate of 1 only, a quarter as many at four times (*derived*); a fixed 38 ticks would land the 2 m fall 2.53 s after it left at four times, 1.89 s late, and land water at a rate of 0 while the state stands still. A face's film speed goes as q^(2/5), and its delay is taken at the solved discharge (a choice; the error is a fraction of a second). The link is a ring of ticks' lip sums **on the card**, beside the step (a read-back arrives later than a 2 m fall lands), each kept with its tick's length; it releases what has been in flight for the delay, a tick's sum split by length where the delay ends inside it, shared over the releasing tick's sub-steps by their lengths, so the volume is exact. **The water in flight is counted** in the ledger as the link's own store, Q √(2H/g): 0.064 m³ and 1.4 m³ on the two cases.

| upper tile | lower tile | the link |
|---|---|---|
| asleep | asleep | today's baked fall |
| awake | asleep | the lip's live sum, delayed, into the lower seam's count (ADR-0083's third decision) |
| asleep | awake | the solved discharge, delayed: ADR-0083's source |
| awake | awake | the lip's live sum, delayed, into the pool |

A link wakes full of the solved discharge, its baked answer (ADR-0080's fourth decision); at a retirement the lip's input returns to the solved discharge and the ring drains within one delay, counted. A save drops its contents, counted, as ADR-0083's seventh decision drops the ledger's balance, and a load refills it with the solved discharge; a stale reach's link is saved with its depth and momentum (ADR-0080's third and eighth owner's decisions). **Determinism**: `derived`, its input being the card's edge sum (ADR-0080's eleventh decision); on one device a function of the ticks, since the delay is fixed state time, the ticks' lengths are in their records, and the sum is in a fixed order. The other periods this design counts are state time too: the routing's interval (choice 1), and ADR-0083's settle check, whose 30 ticks plus 30 are 1 s at a rate of 1 and r s at a rate r, so the by-need margin a front needs at 4 m/s is 16 cells times the rate (64 cells, a whole tile, at four times; *derived*). A link between sleeping tiles reads the solve alone.

**The foot.** The arriving mass enters the pool's cells under the landing segment, at the projectile's distance from the lip (Rand's L_d is shorter and his range at drop numbers near 10⁻⁵ is not read). A height field takes the horizontal momentum, ρ q v_b a metre into a pool deeper than Rand's sequent depth, ρ q²/y_1 along a floor or a shallower pool where Rand's toe applies; the vertical part is the plunge's roller and spray, which no height field holds, and its energy (ρ g q H a metre less what is kept) is the foam's source in ADR-0080's sixth decision's terms. **That source is not built**: the foot's water is added after the step's transport, so the scheme's loss never holds it and the foot makes no foam (W193's is fed by that loss alone). A changing fall sends a long wave of about Δq / c each way into the pool: 5 to 9 mm when the forest stream's fall dries, 41 to 82 mm at ten times its discharge (*derived*). Into a sleeping body the foot is today's plunge disc and the water goes to the body's seam count.

**The picture.** Each drawn quantity is the baked fall's closed form at the live q (the sheet as q^(2/3), the landing as q^(1/3), the break-up as q^(2/3) by S104's scaled form or q^0.319 by Horeni's drawn rule, six-fold apart on the forest stream, which W257 settles; the mist by the discharge broken to fines, never the impact speed alone, which would leave mist over a dry face), so **at the solved discharge a live fall draws the baked one's bytes**, which is how ADR-0083's sixth decision is met and tested. Towards nothing: no sheet under d_c 1 cm (11 % of the forest stream's discharge), rivulets under about 1.4 × 10⁻⁴ m²/s, then wet rock drying by the ground's store (W197). At ten times: the forest stream's 2 m fall lands 1.26 m out instead of 0.58 and stays a fall, a 1 m drop barely, a 0.5 m step drowns into S103's hole, which the draw must then take. The sheet stays rigid while its path holds within a tolerance and is moved in the vertex stage through the deformed-vertex pool beyond it (the path is a closed form of a vertex's column and travel time): under 0.01 ms a fall for 4,096 vertices, an **estimate**; the per-frame structures of a deformed instance are the larger cost and **not estimated**. A CPU re-cook at each change of path is the alternative, free while q holds.

**Choices for the owner.**

1. **What "live" covers.** *(a)* **Free falls and faces, as links**, only where both ends are live places. Costs the ring and the critical edge's input (W255), the foot source, the picture's path; the ceiling and ADR-0083's consequences untouched. Meets the wish where a fall joins two live places, which on the forest is rare. *(b)* **(a), and the steep baked reaches between live places routed** at the live discharge, falls along them as links at the routed q. Costs a routing pass over the reach's stations (Δx 0.5 m, the stations being 0.5 to 1 m apart there) at an interval of state time chosen a reach from its wave speed and chosen again as the discharge moves it: 0.29 to 0.75 s over the forest line's 0.67 to 1.75 m/s, since Muskingum's coefficients stay non-negative only for a Courant number between 2X and 2(1 − X), 0.83 to 1.17 at the slow end and 0.94 to 1.06 at the fast (*derived*: the method's arithmetic; Ponce's page sets no such limit), the baked channel's sheet drawn at a q that changes (its ripples' speed and its white by the routed speed and Froude number), and a record that reads ADR-0083's "a live reach on a step-pool or cascade reach" as the two-dimensional step only. Meets the wish on most of the forest's falls if the inference above holds; a change faster than 4.5 to 6 s arrives smoothed, a 10 s period keeping 2 to 81 % of its amplitude a 100 m. *(c)* **A steep-slope form of the equations run on steep reaches and faces, the ceiling moved.** The only one that draws a surge's front down a cascade as it is; but its sources are read as far as two abstracts, a 0.25 m cell holds no step and no clast, roll waves begin past a Froude number of 1.5, and a free nappe is in the air whatever the equations, so (c) still needs (a). *Recommended*: **(b), built as (a) first**: it meets the wish where the forest's falls are, by methods whose limits are read, and moves no ceiling for the step.
2. **Whether live falls pass the ceiling**, which the accepted record leaves to ADR-0084, and with it the consequence forbidding a live reach on a step-pool or cascade reach, which stood as written until then. Under (a), this design's reading is that a link runs no step past the 0.10 and so passes nothing; the owner's words read the ceiling as covering falls, so the record says which. Under (b), the record would also read that consequence as the two-dimensional step only, so that routing is allowed on such reaches: a supersession of the consequence as written, and it says so. Under (c), the ceiling is superseded where the steep form runs. *Recommended*: the record under (b), stating both readings.
3. **What a fall does at a sleeping tile.** *(a)* **The link carries the live side's water into the sleeping side's seam count (the table above), and the foot's tile wakes by need** as ADR-0083's fifth decision states the bound, by the pool's level near the foot standing off the baked answer by more than max(0.05 E, 1 mm); in discharge that is about 8.5 % (*derived* from a channel's Manning rating, which is not how a pool answers at a foot, so a guide only). Nothing new beyond decision 3's rule along a link. *(b)* A link wakes both its ends together: no seam at a foot, but the foot's tile is awake whenever the lip's is, 0.18 to 0.34 MB and about 0.0002 ms a tile (ADR-0083's estimates). *(c)* A fall is live only with both ends awake: no seam count, but its look switches as a walker passes. *Recommended*: (a).

**The owner's choices (2026-12-02).** Choice 1 is (c), "a steep slope solver, possibly a constexpr branch from the normal solver", read as a compile-time variant chosen a tile at load, and "we need to see if we can accurately represent them" as a study before it is built; choice 2, "b sounds fine", read as routing acceptable and held as the fallback the study decides on; choice 3 is (a) "to start with", built as a swappable policy, a `tunables::Enum` of the three options that nothing in a ring, the ledger or a save depends on. The design's reading, which ADR-0084 settles; the whole answer and the scene (W259) are on [the grounding page](../experiments/live-falls-grounding.md#the-owners-choices-and-the-scene-they-ask-the-water-to-be-held-to-2026-12-02).

**The build that follows.** W255, the link: the critical edge's tick sum as its input, the ring, the foot as a source with its momentum, the in-flight store in the ledger, the sleeping-end rule as the swappable policy, the reference then the card, held by the two cases (0.64 and 1.43 s of state time, 38 and 86 ticks at a rate of 1; the volume exact; a dry and a tenfold change; a rate changed in mid-flight, and a rate of 0). W257, the picture: the drawn quantities at the live q, which break-up length, the brink's draw-down, the baked fall's bytes at the solved q, the path moved in the vertex stage past its tolerance, the limits at nothing and at ten times. W258 ([steep-slope-form](../experiments/steep-slope-form.md)): on a steep bed the reconstruction errs more than the form corrects, so its mend comes first. W261: falls counted by the reach their ends sit in, then routing. Without an id: the foot's foam once W193 carries it. ADR-0084 accepted 2026-12-02.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph,
the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | this capability stands alone |
| Component and event types | none | none yet: the reference is driven by its cases; how a world saves a state is W173's design |
| Tick scheduler entry | none | none yet: a caller steps a `Solver`; which phase owns the water's tick is the design's |
| Render-graph passes | none | the reference draws nothing |
| Content-build derived step | none | nothing is precomputed |
| Protocol methods | none | not needed |
| Tunables | none | run-time parameters arrive in `Config`; whoever owns a solver fills it |
| LOD policy | none | the reference has one resolution; the water's grid and LOD are W173's design |
| Determinism | `water_state::k_determinism` = `hashed` | above, "Determinism" |
| Zero cost when unused | plan 11 §11.10: nothing exists until a caller makes a `Solver` | a scene with none allocates and runs nothing |
| Tests and size table | `tests/water_state_tests.cpp`, `tests/hollow_tests.cpp`, `tests/fall_link_tests.cpp`; `tests/size_table.cpp` pins `Ledger`, `CarriedLedger`, `Edges` and `FallLinkLedger` (the state has no per-cell struct) | the cases above |
| Bench | `domain/water_state/bench/water_state_bench.cpp` | one step at three grids; the numbers are under "Testing" |
| Removal proof | `ENGINE_WITH_WATER_STATE`, off in the minimal build | works |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_WATER_STATE=OFF`) drops the
module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and
is listed there under `disabled_capabilities`. Everything else must still build and pass.
