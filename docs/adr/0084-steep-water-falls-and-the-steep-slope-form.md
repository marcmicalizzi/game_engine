# ADR-0084: Steep water: falls are links, a steep-slope form of the step is shown accurate before it runs, the reconstruction is mended first, and steep reaches are routed where no form holds them

- **Status:** Accepted
- **Date:** 2026-12-02 (accepted by the owner 2026-12-02, each of the five choices as recommended)
- **Plan references:** docs/plan/05-simulation.md §5.15 (the capability inventory's "Fluids and water surfaces"), docs/plan/11-performance-principles.md §11.4 (branch-free hot paths and `constexpr` dispatch) and §11.10 (absent capabilities are free). Builds on [ADR-0083](0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md) (decision 2 and its consequences, the question its acceptance left to a later record), [ADR-0080](0080-water-carries-a-state.md) (decisions 4, 5, 10 and 11) and [ADR-0081](0081-a-frame-records-the-ticks-a-simulation-owes.md) (decision 1, a tick's length in state time).
- **Docs touched:** `docs/experiments/steep-slope-form.md` (W258), `docs/experiments/live-falls-grounding.md` and `docs/subsystems/water_state.md` ("Falls live in the mixed tier (W256)"), `docs/adr/README.md`, `docs/roadmap.md` (W255, W257, W258, W259, W260, W261)

## Context

ADR-0083 was accepted on 2026-12-02 with one possible exception the owner named: "it would be nice to have waterfalls be live as well which would exceed the 10% slope ceiling". Its acceptance says: "whether live falls pass the ceiling is not decided in this record: roadmap W256 designs it and a later record decides it, and until that record the consequence forbidding a live reach on a step-pool or cascade reach stands as written". This is that record.

Roadmap W256 designed falls in the mixed tier ([live-falls-grounding](../experiments/live-falls-grounding.md), [water_state](../subsystems/water_state.md#falls-live-in-the-mixed-tier-w256)): a baked fall's every discharge-dependent part reads one number, q at the lip, so a live fall is that q as a function of the tick; a free nappe and a face are links the two-dimensional step never runs on; a step-pool or cascade reach between live places can be routed down its baked stations. It put three choices to the owner, and the owner answered the same day (below). The first answer asked for a study before anything is built; roadmap W258 is that study ([steep-slope-form](../experiments/steep-slope-form.md), read and derived, nothing built). Its finding is what this record adds to the owner's choices: on a steep bed the reference's hydrostatic reconstruction errs by more than any steep-slope form corrects.

Two facts of the tree frame every clause below. **A channel's reach is classed by its slope alone** ([channels](../subsystems/channels.md)): plane-bed to 0.03, step-pool to 0.065, cascade to 0.2, bedrock or colluvial above. So ADR-0083's consequence forbidding "a live reach on a step-pool or cascade reach" keeps the step off every channel reach from 0.03 to 0.2, whatever its form. And **inside an awake tile the step runs on every cell**, whatever the ground's slope: a bank, a dam's face, terrain a surge crosses. ADR-0083's limits decide which channel reaches go live, not which cells of an awake tile are stepped.

Nothing in this record is built.

## Decision

**Accepted by the owner on 2026-12-02, each of the five choices as recommended**, so each choice's *Recommended* text is the decision. The question put to them, whole: "Accept ADR-0084, steep water, with its five recommended choices?". Their answer, whole: "Accept as recommended". What that takes, in this record's terms: choice 1, the trusted angle of 30°, reopened when an experiment's numbers are read and case 2 holds at it; choice 2, 0.25 m cells with the reconstruction mended and the friction law chosen per tile, a finer class only if the uniform case fails at 0.25 m with the mend and passes finer; choice 3 (a); choice 4, the mend first; choice 5 (b). The record's reading of the owner's earlier answer "2) b sounds fine", which the section "What the owner has chosen" put to the owner as the record's own reading, to confirm or correct, and its adoption of the owner's reading of the ceiling, went to the owner inside this record and were accepted with it; the owner corrected neither. The supersessions listed under "What this record supersedes" are in force as that list conditions them: for a link and a routed step-pool or cascade reach from this acceptance; for steep-form tiles, up to the trusted angle, only once the form has passed W258's cases 1 to 5 in the reference; the clause that held under choice 3(b) only is not taken, since 3(a) was. Nothing is built. Three parts follow, kept apart: what the owner had already chosen; what follows without a choice; and the choices as they were put, each with what it costs and its recommendation, so the alternatives not taken stay on the record. Then what it supersedes.

### What the owner has chosen (2026-12-02)

Their answer to W256's three choices, whole and as typed:

> "1) so i like a steep slope solver, possibly a constexpr branch from the normal solver, we need to see if we can accurately represent them, but that gives us the most flexibilty and possible realism to represent in potential dynamic environments.
>
> (on that i actually have an idea for a test scene once we're ready on that. a river waterfall, and a few streams, feeding into a dam basin, with a stream following after the dam to another waterfall, then a flood gates opened, first causing jets of water to erupt from the bottom of the dam, creating new waterflows, followed by a scripted dam break, which turns the feeding river into a waterfall, or at least over steep rocks, and makes the feeding waterfall height increase, and temporarily significantly increases the flow rate of the output river and waterfall, before it all settles down to calm. there should be obstacles in the output river, some already with flow around them, others that are out of the water at normal flow, but end up in the water with the massively increased flow. i think that ends up strongly exercising a lot of water mechanics all at once. future test anyways, i know we aren't there yet.)
>
> 2) b sounds fine
>
> 3) recommendation is good to start with but let's implement it in a way that it's not set in stone and we can change it if we find it's insufficient"

What each answer settles, no further than its words:

- **1.** W256's choice 1 was what "live" covers: (a) falls and faces as links; (b) (a) with the steep baked reaches between live places routed; (c) a steep-slope form of the equations run on steep reaches and faces, the ceiling moved. The owner chose a steep-slope solver, (c), suggesting "possibly a constexpr branch from the normal solver", and asked that it be shown accurate first ("we need to see if we can accurately represent them"). So the form is wanted, and **nothing of it runs on the card or in a scene until it has passed its cases in the reference** (choice 4). W258 is the showing's first leg. The test scene is roadmap W259.
- **2.** W256's choice 2 was **"Whether live falls pass the ceiling"**. It was keyed to choice 1's options. Under (a), a link runs no step past 0.10 and so, by the design's reading, passes nothing, while the owner's words read the ceiling as covering falls, so the record was to say which. Under (b), the record would also read ADR-0083's forbidden live reach as the two-dimensional step only, so that routing is allowed on such reaches, a supersession it would state. Under (c), the ceiling is superseded where the steep form runs. Its recommendation was "the record under (b), stating both readings". The owner answered "b sounds fine". This record reads that as the record under (b): routing allowed on step-pool and cascade reaches, and both readings of the ceiling stated (below). That reading of three words is this record's; it and the record's adoption of the owner's reading of the ceiling (below) went to the owner inside this record and were accepted with it on 2026-12-02; the owner corrected neither.
- **The two answers together.** The first answer prefers a steep-slope form, W256's choice 1 (c). The second took choice 2's record for (b), the routed option. This record reconciles them as follows. The form passes the ceiling only where and once it has been shown accurate (choice 2's (c) clause, made conditional). Routing carries the steep reaches meanwhile, and wherever no form holds them (the steps of a step-pool or cascade reach, W258 §4). This reconciliation went to the owner inside this record and was accepted with it on 2026-12-02.
- **3.** W256's (a), to start: a link whose lower end sleeps carries the live water into that tile's seam count, and the foot's tile wakes by need, "not set in stone". **This record's way of meeting that** is one policy of the link, a `tunables::Enum` of W256's three options, read when a tile wakes or sleeps and never in the step. Nothing in a link's ring, the ledger or a save depends on which is selected. The enum is the record's means, not the owner's words.

### The two readings of the ceiling, for a link and for a routed reach

ADR-0083 says nothing of links or routing; its ceiling is decision 2's "0.10 as a ceiling no setting passes".

- **The owner's reading**: a live fall "would exceed the 10% slope ceiling". Live water past 0.10, whatever carries it, passes the ceiling. Under it, this record supersedes the ceiling for a link (a free nappe, a face's film) and for a routed step-pool or cascade reach.
- **The design's reading** (W256): the ceiling bounds the two-dimensional step. A link runs no step and a routed reach runs none, so neither passes anything and nothing is superseded for them.

Under either reading both are allowed now that this record is accepted. **This record adopts the owner's reading**, so the supersession is explicit (the list below), and the record's acceptance settled the question ADR-0083 left open. Choosing the design's reading instead would have removed the first bullet of that list and changed nothing built.

### What follows, not a choice

From the accepted records, the tree's rules and W258's finding:

- **The form is a compile-time variant chosen a tile, never a branch a cell.** This follows from the tree's rule that data-selected dimensions are compile-time variants (AGENTS.md, "Conventions"; plan 11 §11.4, no data-dependent branch in an inner loop), as W256's design argued. The owner's "possibly a constexpr branch" is that rule's form.
- **A free nappe and a face past the trusted angle are links**: the water is in the air, or on a face whose film is a closed form of q (roadmap W255 builds the link, W257 draws it). Whether a link passes the ceiling is the reading above.
- **No depth-averaged form holds** steps or clasts under the cell, a brink's curvature, a free nappe or the air a steep chute takes in (W258 §1 and §4). A step-pool or cascade reach is therefore never represented by its steps in the step at 0.25 m, whatever form runs.
- **The scheme binds before the form.** On a plane bed the reference's hydrostatic reconstruction drives a supercritical sheet thinner than the bed's fall across one cell by g h²/2 a cell, an effective slope of h / (2 Δx) whatever the bed's. Delestre, Cordier, Darboux and James (2012, read) found the same condition. Transcribed and run on planes at 0.25 m cells (*derived*, W258 §3):
  - a thin sheet settles 64 % too deep at a slope of 0.37 and 141 % at 45°;
  - a rough subcritical bed at 40 %, its discharge fed through the faces, settles 30 % too shallow.

  The steep-slope form's own correction of the uniform depth is 8 % at 0.37 and 57 % at 45° (*derived*, W258 §1). Under a thin sheet the depth goes as the cell to the 3/13 (*derived*), so a finer cell is a poor cure: a 5 % error at 0.37 needs a cell of about 1.9 cm. So **the reconstruction's mend comes before the form**: a form measured on today's reconstruction would fail its own uniform case for the scheme's reason.
- **Under 0.10 a form buys nothing**: it moves a uniform depth by 0.1 % at 0.03 and 0.6 % at 0.10 (*derived*). ADR-0083's "revisit when" asked that Costabile and Maranzoni's Manning adjustment be read in full and weighed for 0.03 to 0.10 before any steep-slope solver. W258 weighed an adjustment derived from the abstract's description, the paper not read (§1 and §5 there). By that derivation neither the adjustment nor the form is needed there, because the reconstruction and the grid bind. **The revisit item is not closed by a reading**: their own adjustment stays to be read in full.
- **No source read shows a steep-slope form accurate in numbers at any angle.** The forms were read as abstracts (Maranzoni and Tomirotti 2022 and 2023; Costabile and Maranzoni 2026). The experiments named reach 31° (a non-hydrostatic model) and a slope of 50 % (data not read). W258's cases 1 to 5 are what would show it here.
- **Nothing derived from the bed is kept between steps** (ADR-0080 decision 5: the bed is a state the step may find changed, moving on its own clock). So the bed's angle at a face is computed in the step from the bed. A tile's form is re-derived from the bed by the step itself: a pass over the tile's bed before its faces, taking the largest gradient of any cell, decides which variant steps the tile this step.
  - On the card that pass writes the two forms' tile lists for indirect dispatch.
  - *Estimated* cost: one more read of the bed, 4 bytes a cell against the roughly 44 a conventional sub-step moves, so about a tenth more of a sub-step's traffic, plus one more dispatch.

  Keeping the choice between steps instead would supersede decision 5's "nothing derived from the bed is kept between steps"; this record does not offer that.

### The choices put to the owner

**1. The steepest slope the steep form is trusted to.**
- *(a)* **30°**, under the steepest experiments named; ground steeper is a link. No source shows the form accurate there either: the angle is where experiments exist, and W258's second case decides it.
- *(b)* 20°, where the form starts to differ (8 % in depth): it buys little over the conventional form.
- *(c)* 45°, past every experiment named.

Which the owner's scene needs depends on its dam. A concrete gravity dam's downstream face is commonly said to stand at about 51 to 55° (**not read**: from memory, unchecked), a link under any of the three. An embankment dam's is far flatter, of the order of 1 in 2 to 1 in 3, about 18 to 27° (**not read**), which is solver ground under (a). *Recommended*: (a), reopened when an experiment's numbers are read and case 2 holds at the angle.

**2. The cell class of a steep tile.**
- *(a)* **0.25 m**, with the reconstruction mended and the friction law chosen per tile (Manning or Ferguson's, a second compile-time variant). It costs:
  - about 1.2 to 2.8 times a conventional tile a frame (*estimate*);
  - plus the mend's own cost, which was not read;
  - plus the per-step pass that chooses the form (about a tenth of a sub-step);
  - and, unless the steep reach is a domain of its own, the doubled sub-steps of every gentle tile in its domain.

  It holds no steps.
- *(b)* 0.125 m: eight times the cost an area. Still no step every two cells and no nappe, and under a thin sheet the error falls only as the cell to the 3/13.
- *(c)* 0.0625 m: sixty-four times.

*Recommended*: (a); a finer class only if the uniform case fails at 0.25 m with the mend and passes finer.

**3. Where the steep form runs, and what carries the rest.** Defined by the reach classes and by the bed's gradient, both measured, never by a generator's output.
- *(a)* **Routing for step-pool and cascade reaches (0.03 to 0.2); the steep form on a channel's bedrock and colluvial reaches (past 0.2) up to the trusted angle, and on ground inside an awake tile that is no classed reach of a channel** (a bank, a dam's face, terrain a surge crosses). There a tile whose bed has any cell steeper than 0.10 is a steep tile. Links carry lips, nappes and ground past the angle. ADR-0083's consequence still keeps the step, in either form, off step-pool and cascade reaches; this record reads it as the two-dimensional step only, so routing may run there.
- *(b)* The steep form on every channel reach past 0.10, with Ferguson's law as its resistance, and no routing. One method, but a boulder reach is drawn as a smooth sheet with nothing gained over the baked look, and on today's reconstruction 30 % shallow. **It needs more supersession**: ADR-0083's consequence would have to be superseded for the two-dimensional step itself on step-pool and cascade reaches, for steep-form tiles only, once the form passes cases 1 to 5. This record offered that clause only if (b) were taken.
- *(c)* Routing only, with no steep form. Cheapest, but the scene's dam-break wave and its newly exposed banks then have conventional steps on steep ground, and the owner's first answer is not met.

*Recommended*: (a).

**4. The order of the work.**
- *(a)* **The reconstruction's mend first**, read whole from one published mend (Chen and Noelle 2017, or Xia and others 2017; read so far as search summaries) and held by W258's cases 1 and 2 in the conventional form. The reference's pinned hashes either stay or are moved by the mend, with the move and its reason stated in the change that makes it. Then the friction law, then the form, then the card.
- *(b)* The form first, judged later. It would fail its uniform case for the scheme's reason and say nothing about the form.

W199's candidate (Berthon and Michel-Dansac) keeps frictionless moving states and was not read to hold a friction-balanced sheet, so it is not assumed to be the mend. *Recommended*: (a).

**5. Whether any setting may raise the conventional form's live limit above the 0.03 default before the reconstruction's mend passes its uniform case.**

ADR-0083 names a tension here without resolving it. Its decision 2 takes "live under 0.03" with "0.10 as a ceiling no setting passes", which supposes some setting between the two. But its consequence keeps every channel reach from 0.03 upward off the step (the classes above). So a setting between 0.03 and 0.10 could only ever reach ground that is no classed reach of a channel. Today no such setting exists.

W258 measured that range at 0.25 m with the discharge held (*derived*):
- W251's channel at 5 × 10⁻⁴ errs by 0.2 mm against an 8.4 mm bound.
- Reaches under 0.03 stay inside the mixed tier's bound, at most 2.5 mm against 4.3 mm.
- A rough subcritical sheet at 0.10 passes: 0.9 mm against 3.0 mm.
- A thin supercritical sheet at 0.10 does not: it stands 38.7 mm deep against a normal 34.3 mm, **4.4 mm too deep** against a bound of 1.7 mm.

A tile that cannot meet its bound never retires while an observer is near.

The options:
- *(a)* **Leave it open**: a setting, if one is ever added, may raise the limit toward 0.10, and a thin fast sheet there keeps its tiles awake a few millimetres off the baked answer.
- *(b)* **No setting above 0.03 until the mend's uniform case passes.** This costs nothing today, since no setting exists and the forest stream is at most 5 × 10⁻⁴.
- *(c)* Above 0.03 only where the steady solve's Froude number is under 1. This keeps more live, but it is a second rule for the same range that the mend removes.

*Recommended*: (b). It is **a decision inside ADR-0083's bound**: it lowers nothing ADR-0083 grants and supersedes nothing.

### What this record supersedes

ADR-0083 is accepted and is not edited; an accepted ADR-0084 is where these clauses are read as superseded:

- **ADR-0083's decision 2, "0.10 as a ceiling no setting passes"**, under the owner's reading adopted above: superseded for **a link** (a free nappe, a face's film) and for **a routed step-pool or cascade reach**, neither of which runs the two-dimensional step.
- **ADR-0083's consequence "Forbidden from here on: a live reach on a step-pool or cascade reach"**: read as forbidding the two-dimensional step there only, so that routing the live discharge down such a reach's baked stations is allowed. Under choice 3(b) only, which was not taken, it would also have been superseded for the two-dimensional step itself on those reaches, for steep-form tiles, once the form passes W258's cases 1 to 5.
- **ADR-0083's decision 2, "0.10 as a ceiling no setting passes"**: superseded for tiles of the steep-slope form, up to the trusted angle (choice 1), and only once the form has passed W258's cases 1 to 5 in the reference. Until then the ceiling stands for every tile the step runs on.

It does **not** supersede:
- the default of 0.03 (choice 5 keeps inside it);
- ADR-0083's edges, tiles, bound, ledger, save and drawing rules;
- ADR-0080's decision 5, which the form's choice keeps (above);
- everything else of ADR-0083, ADR-0080 and ADR-0081.

## Consequences

As taken, each choice as recommended:

- **The reference changes first.**
  - It gains a mended reconstruction, held by a still lake and a uniform sheet on steep planes; the pinned hashes stay or are moved by the mend with the reason stated.
  - It then gains a friction law (Manning or Ferguson's) and a steep-slope form, each as a compile-time variant chosen a tile each step, never a cell, with the steep form held by W258's cases 1 to 5.
  - The card follows by a specialization constant a variant.
- **A tile's form is derived from the bed by the step**, every step, never from its water. A face between tiles of the two forms is one number for both its cells.
- **Links are built as W255 and W257 design them, with the owner's scene adding two things.** First, lips are found from the bed and open at run time when water crosses them over a free drop. Second, a drop is the lip less the foot's live level, so each tick's lip sum is tagged with its landing time at launch rather than released after one delay fixed at load (W258 §8).
- **Routing runs on step-pool and cascade reaches between live places**, at an interval of state time chosen a reach from its wave speed (W256).
- **Determinism.**
  - The reference is `hashed` in every form, using only correctly rounded operations: cos θ = 1 / √(1 + s²), and Ferguson's power through `det::exp` and `det::log`.
  - The card is `derived`, as ADR-0080 decision 11 already makes it.
  - A link and a routed reach take the card's edge sums and are `derived` (W256).
  - A tile's form, computed from the bed each step, is as `hashed` as the step that computes it; whether a lip is a fall at a tick reads the live state and is `derived`.
- **A scene with none of it pays nothing**: no steep tile, no second pipeline, no form pass, no branch, today's bytes; no link, no ring; no routed reach, no pass.
- **Forbidden from here on:**
  - a steep-slope tile on the card or in a scene before the form passes cases 1 to 5 in the reference;
  - a tile's form chosen per cell, from its water, or kept between steps;
  - a held cell as the inlet of a subcritical case;
  - a link's delay fixed at load where its foot's level can move.

## What it costs

*Estimates*, nothing measured:
- **A steep tile at 0.25 m:** 1.2 to 2.8 times ADR-0083's 0.00023 ms a tile a frame, about 0.0003 to 0.0006 ms, before the reconstruction's mend, whose cost was not read. Its fast water sets one or two sub-steps a 60 Hz tick at a world rate of 1 and up to five at four times; a domain shares one count, so a steep reach in a gentle domain doubles that domain's steps.
- **The form's pass:** about a tenth of a sub-step's traffic in a domain that has any steep ground.
- **A finer class:** eight or sixty-four times an area.
- **Memory:** nothing kept for the bed's angle.
- **A link and routing:** W256's costs. A routing pass over a reach's stations runs every 0.29 to 0.75 s of state time on the forest's steep line; its time was not estimated.
- **A scene with none of it:** nothing.
- **Which tiles are steep tiles** (added at the acceptance, 2026-12-02; it changes no choice): by choice 3(a)'s rule a tile holding any cell steeper than 0.10 is a steep tile, and inside an awake tile the step runs on every cell, banks included; so along a channel whose banks are steeper than 0.10, an awake tile that holds a bank is a steep tile even where the reach itself is gentle, at the steep form's arithmetic, about 1.2 to 1.4 times a conventional tile's a sub-step (W258 §6); its sub-steps stay its domain's, set by the fastest water as every tile's are. The engine's own channel cut stands a bank at a rise over run of 1 by default and a bend's cut bank at 3 ([channels](../subsystems/channels.md)), both past 0.10. Both are also past the trusted angle of 30° (choice 1), and choice 3(a) gives ground past the angle to links, while the links W255 designs carry water from a lip to a foot, not along a bank: so what steps a bank's cells past the angle is not settled by this record. The rule counts the bed, never the water (above, and "Forbidden from here on"), so counting only the cells the water stands on would be a later record's change. What steps such cells is settled where the form pass is first built, with the forest stream's count. But no page gives the forest stream's bank slope ([water_state](../subsystems/water_state.md#the-mixed-tier-held-to-one-forest-stream-w194) gives its banks only as the median of all 539 channels, 0.21 m over the level, not their slope), so no page counts the forest stream's steep tiles, and the count is measured before the cost is quoted, at the work list's step 5, where the form pass is first built. None of it applies until the form has passed its cases, since until then the ceiling stands for every tile the step runs on.

## The work that follows

1. Read whole one reconstruction mend (W260), Maranzoni and Tomirotti's two parts through a readable copy, Costabile and Maranzoni's Manning adjustment, and one steep-slope experiment's numbers.
2. In the reference, W258's first three cases on today's scheme as reported cases (W260).
3. The mend in the reference (W260), held by the still lake and the uniform sheet in the conventional form.
4. The friction law as a compile-time variant, held by the rough uniform case.
5. The steep-slope form as a compile-time variant in the reference, with the per-step form pass, held by W258's cases 1 to 5; the trusted angle confirmed on the measured numbers.
6. The card's variants, held to the reference; the form pass and its tile lists; seams between forms; a steep reach's domain or its shared sub-steps.
7. The links (W255, W257), with lips opened at run time and a landing time a launch.
8. Routing (W261) on step-pool and cascade reaches between live places.
9. The owner's scene (W259), once the outlet under a head and the dam's removal as an event are grounded and built.

## Revisit when

- A prototype's uniform case on steep planes passes or fails with the mended reconstruction: choices 1 and 2 are taken again on its numbers, and choice 5 is reopened.
- A steep-slope experiment's numbers are read (Lauber and Hager's to 50 %, Denlinger and O'Connell's 31° flume, or Maranzoni and Tomirotti's laboratory data): the trusted angle is reopened.
- The two-dimensional steep-slope form, or Costabile and Maranzoni's adjustment, is read whole: the variant's place in the face and the cross-slope's use are fixed from the paper, not from W258's one-dimensional derivation, and ADR-0083's revisit item is closed by that reading.
- Routing on a stepped reach is measured against a live one or a measurement, and is found wrong for changes slower than its stated criterion.
