# ADR-0084: Steep water: falls are links, a steep-slope form of the step is shown accurate before it runs, the reconstruction is mended first, and steep reaches are routed where no form holds them

- **Status:** Proposed
- **Date:** 2026-12-02
- **Plan references:** docs/plan/05-simulation.md §5.15 (the capability inventory's "Fluids and water surfaces"), docs/plan/11-performance-principles.md §11.10 (absent capabilities are free). Builds on [ADR-0083](0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md) (decision 2 and its consequences, the question its acceptance left to a later record), [ADR-0080](0080-water-carries-a-state.md) (decisions 3, 4, 5, 10 and 11) and [ADR-0081](0081-a-frame-records-the-ticks-a-simulation-owes.md) (decision 1, a tick's length in state time).
- **Docs touched:** `docs/experiments/steep-slope-form.md` (W258), `docs/experiments/live-falls-grounding.md` and `docs/subsystems/water_state.md` ("Falls live in the mixed tier (W256)"), `docs/adr/README.md`, `docs/roadmap.md` (W255, W257, W258, W259)

## Context

ADR-0083 was accepted on 2026-12-02 with one possible exception the owner named: "it would be nice to have waterfalls be live as well which would exceed the 10% slope ceiling". Its acceptance says: "whether live falls pass the ceiling is not decided in this record: roadmap W256 designs it and a later record decides it, and until that record the consequence forbidding a live reach on a step-pool or cascade reach stands as written". This is that record.

Roadmap W256 designed falls in the mixed tier ([live-falls-grounding](../experiments/live-falls-grounding.md), [water_state](../subsystems/water_state.md#falls-live-in-the-mixed-tier-w256)): a baked fall's every discharge-dependent part reads one number, q at the lip, so a live fall is that q as a function of the tick; a free nappe and a face are links the two-dimensional step never runs on; a step-pool or cascade reach between live places can be routed down its baked stations. It put three choices to the owner, and the owner answered the same day (below). The first answer asked for a study before anything is built; roadmap W258 is that study ([steep-slope-form](../experiments/steep-slope-form.md), read and derived, nothing built). Its finding is what this record adds to the owner's choices: on a steep bed the reference's hydrostatic reconstruction errs by more than any steep-slope form corrects.

Nothing in this record is built.

## Decision

Proposed. Three parts, kept apart: what the owner has already chosen; what follows without a choice; and the choices still the owner's, each with what it costs and one recommendation. Then what it would supersede if accepted.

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

- **1.** A steep-slope form of the step is wanted, as a compile-time variant of the normal solver ("possibly a constexpr branch"), and it is **to be shown accurate first** ("we need to see if we can accurately represent them"). W258 is that showing's first leg; nothing of the form is built until its cases pass (choice 4 below). The test scene is roadmap W259.
- **2.** "b sounds fine": W256's (b) was falls and faces as links, built first, and the steep baked reaches between live places routed at the live discharge. **This record reads it** as routing acceptable on step-pool and cascade reaches, held as the fallback wherever the steep form is not shown accurate or costs too much. That reading of three words is this record's, and accepting the record is the owner's confirmation or correction of it.
- **3.** W256's (a), to start: a link whose lower end sleeps carries the live water into that tile's seam count, and the foot's tile wakes by need. It is built so it can be changed: the rule at a sleeping end is one policy of the link, a `tunables::Enum` of W256's three options, read when a tile wakes or sleeps and never in the step, and nothing in a link's ring, the ledger or a save depends on which is selected.

### What follows, not a choice

From the accepted records and from W258's finding:

- **A free nappe and a face past the trusted angle are links** under every reading: the water is in the air, or on a face whose film is a closed form of q, and no step runs there (roadmap W255 builds the link, W257 draws it). A link runs no step, so it passes no ceiling.
- **No depth-averaged form holds** steps or clasts under the cell, a brink's curvature, a free nappe or the air a steep chute takes in (W258 §1 and §4). A step-pool or cascade reach is therefore never represented by its steps in the step at 0.25 m, whatever form runs.
- **The scheme binds before the form.** On a plane bed the reference's hydrostatic reconstruction drives a supercritical sheet thinner than the bed's fall across one cell by g h²/2 a cell, an effective slope of h / (2 Δx) whatever the bed's (Delestre, Cordier, Darboux and James 2012, read, found the same condition). Transcribed and run on planes at 0.25 m cells (*derived*, W258 §3): a thin sheet settles 64 % too deep at a slope of 0.37 and 141 % at 45°; a rough subcritical bed at 40 %, its discharge fed through the faces, settles 30 % too shallow. The steep-slope form's own correction of the uniform depth is 8 % at 0.37 and 57 % at 45° (*derived*, W258 §1). Under a thin sheet the depth goes as the cell to the 3/13 (*derived*), so a finer cell is a poor cure (a 5 % error at 0.37 needs a cell of about 1.9 cm). So **the reconstruction's mend comes before the form**: a form measured on today's reconstruction would fail its own uniform case for the scheme's reason.
- **Under 0.10 a form buys nothing**: it moves a uniform depth by 0.1 % at 0.03 and 0.6 % at 0.10 (*derived*). ADR-0083's "revisit when" asked that Costabile and Maranzoni's Manning adjustment be weighed for 0.03 to 0.10 before any steep-slope solver; weighed (W258 §5), neither the adjustment nor the form is needed there; the reconstruction and the grid bind.
- **No source read shows a steep-slope form accurate in numbers at any angle.** The forms were read as abstracts (Maranzoni and Tomirotti 2022 and 2023; Costabile and Maranzoni 2026); the experiments named reach 31° (a non-hydrostatic model) and a slope of 50 % (data not read). W258's cases are what would show it here.

### The choices still the owner's

**1. The steepest slope the steep form is trusted to.**
- *(a)* **30°**, under the steepest experiments named; a face steeper is a link. No source shows the form accurate there either: the angle is where experiments exist, and W258's second case decides it.
- *(b)* 20°, where the form starts to differ (8 % in depth): it buys little over the conventional form.
- *(c)* 45°, past every experiment named.

A dam's downstream face is commonly said to stand at 51 to 55° (**not read**), which would make the owner's scene's dam face a link under any of the three. *Recommended*: (a), reopened when an experiment's numbers are read and the case holds at the angle.

**2. The cell class of a steep tile.**
- *(a)* **0.25 m**, with the reconstruction mended and the friction law chosen per tile (Manning or Ferguson's, a second compile-time variant). It costs about 1.2 to 2.8 times a conventional tile a frame (*estimate*), plus the mend's own cost (not read). Unless the steep reach is a domain of its own, it also doubles the sub-steps of every gentle tile in its domain. It holds no steps.
- *(b)* 0.125 m: eight times the cost an area. Still no step every two cells and no nappe, and under a thin sheet the error falls only as the cell to the 3/13.
- *(c)* 0.0625 m: sixty-four times.

*Recommended*: (a); a finer class only if the uniform case fails at 0.25 m with the mend and passes finer.

**3. Where the steep form runs, and what carries the rest.**
- *(a)* **Routing for step-pool and cascade reaches, the steep form for smooth steep beds** (a spillway or a slab within the trusted angle, a bank the water newly runs down, a dam break's wave down a smooth valley), and links for lips, nappes and faces past the angle.
- *(b)* The steep form on every reach past 0.10, with Ferguson's law as its resistance, and no routing. One method, but a boulder reach is drawn as a smooth sheet with nothing gained over the baked look, and on today's reconstruction 30 % shallow.
- *(c)* Routing only, with no steep form. Cheapest, but the scene's dam-break wave down the valley and its newly exposed banks then have no live water, and the owner's first answer is not met.

*Recommended*: (a).

**4. The order of the work.**
- *(a)* **The reconstruction's mend first**, read whole from one published mend (Chen and Noelle 2017, or Xia and others 2017; read so far as search summaries) and held by W258's first two cases in the conventional form and the reference's pinned hashes. Then the friction law, then the form, then the card.
- *(b)* The form first, judged later. It would fail its uniform case for the scheme's reason and say nothing about the form.

W199's candidate (Berthon and Michel-Dansac) keeps frictionless moving states and was not read to hold a friction-balanced sheet, so it is not assumed to be the mend. *Recommended*: (a).

**5. The conventional form's own cap until the reconstruction is mended.** ADR-0083 as accepted keeps reaches live under 0.03 by default, and lets a setting raise that toward 0.10, "a ceiling no setting passes". W258 measured that range at 0.25 m with the discharge held (*derived*):
- W251's channel at 5 × 10⁻⁴ errs by 0.2 mm against an 8.4 mm bound.
- Reaches under 0.03 stay inside the mixed tier's bound, at most 2.5 mm against 4.3 mm.
- A thin supercritical sheet at 0.10 does not: it stands 4.4 mm deep against a bound of 1.7 mm.

A tile that cannot meet its bound never retires while an observer is near.

The options:
- *(a)* **Leave ADR-0083 as accepted, with the error stated**: a setting may still raise the live limit toward 0.10, and a thin fast reach there keeps its tiles awake and stands a few millimetres off the baked answer. Nothing changes now.
- *(b)* **No setting past 0.03 until the mend's uniform case passes in the conventional form**, then ADR-0083's range returns. It costs any scene that wanted reaches between 0.03 and 0.10 live until the mend, and nothing for the forest stream (at most 5 × 10⁻⁴).
- *(c)* Past 0.03 only where the steady solve's Froude number at the reach is under 1, a property any reach can be measured for, since the rough subcritical reaches at 0.10 met the bound (0.9 mm against 3.0 mm). This keeps more live, but it is a second rule for the same range that the mend removes.

*Recommended*: (b), lifted by the mend's case.

### What this record would supersede, if accepted

ADR-0083 is accepted and is not edited; an accepted ADR-0084 is where these clauses are read as superseded:

- **ADR-0083's consequence "Forbidden from here on: a live reach on a step-pool or cascade reach"** is read as forbidding the two-dimensional step there only, so that routing the live discharge down such a reach's baked stations is allowed (the owner's second answer, as read above).
- **ADR-0083's decision 2, "0.10 as a ceiling no setting passes"**, is superseded for tiles of the steep-slope form only, up to the trusted angle (choice 1), and only once the form has passed W258's cases in the reference. Until then the ceiling stands for every tile.
- **If choice 5 is taken as (b): ADR-0083's decision 2 as it lets a setting raise the live limit between 0.03 and 0.10** is superseded for the conventional form until the reconstruction's mend passes its uniform case.

It does **not** supersede:
- that a link runs no step and so passes no ceiling;
- the default of 0.03;
- ADR-0083's edges, tiles, bound, ledger, save and drawing rules, and everything else of ADR-0083 and of ADR-0080 and ADR-0081.

## Consequences

If taken as recommended:

- **The reference changes first.** It gains a mended reconstruction held by a still lake and a uniform sheet on steep planes, with the conventional form's pinned hashes either unchanged or moved by the mend with the reason stated. It then gains a friction law (Manning or Ferguson's) and a steep-slope form, each as a compile-time variant chosen once a step, never a cell, with the steep form held by W258's cases. The card follows by a specialization constant a variant.
- **A tile's form comes from its bed.** It is chosen at load, and again at the tick of an event that changes the bed (ADR-0080 decision 5), never from its water. A face between tiles of the two forms is one number for both its cells.
- **Links are built as W255 and W257 design them, with the owner's scene adding two things.** First, lips are found at load from the bed and open at run time when water crosses them over a free drop. Second, a drop is the lip less the foot's live level, so each tick's lip sum is tagged with its landing time at launch rather than released after one delay fixed at load (W258 §8).
- **Routing runs on step-pool and cascade reaches between live places**, at an interval of state time chosen a reach from its wave speed (W256).
- **Determinism.**
  - The reference is `hashed` in every form, using only correctly rounded operations: cos θ = 1 / √(1 + s²), and Ferguson's power through `det::exp` and `det::log`.
  - The card is `derived`, as ADR-0080 decision 11 already makes it.
  - A link and a routed reach take the card's edge sums and are `derived` (W256).
  - A tile's form and the set of lips are functions of the bed and the events, so they are `hashed`; whether a lip is a fall at a tick reads the live state and is `derived`.
- **A scene with none of it pays nothing**: no steep tile, no second pipeline, no branch, today's bytes; no link, no ring; no routed reach, no pass.
- **Forbidden from here on:**
  - a steep-slope tile before the form passes its cases in the reference;
  - a tile's form chosen per cell or from its water;
  - a held cell as the inlet of a subcritical case;
  - a link's delay fixed at load where its foot's level can move.

## What it costs

*Estimates*, nothing measured:
- **A steep tile at 0.25 m:** 1.2 to 2.8 times ADR-0083's 0.00023 ms a tile a frame, about 0.0003 to 0.0006 ms, before the reconstruction's mend, whose cost was not read. Its fast water sets one or two sub-steps a 60 Hz tick at a world rate of 1 and up to five at four times; a domain shares one count, so a steep reach in a gentle domain doubles that domain's steps.
- **A finer class:** eight or sixty-four times an area.
- **Memory:** 0 to 8 bytes a cell for the bed's angle, against 44.1 today.
- **A link and routing:** W256's costs. A routing pass over a reach's stations runs every 0.29 to 0.75 s of state time on the forest's steep line; its time was not estimated.
- **A scene with none of it:** nothing.

## The work that follows

1. Read whole one reconstruction mend, Maranzoni and Tomirotti's two parts through a readable copy, and one steep-slope experiment's numbers.
2. In the reference, W258's first three cases on today's scheme as reported cases.
3. The mend in the reference, held by the still lake and the uniform sheet in the conventional form; choice 5's cap lifted when it passes, if (b) is taken.
4. The friction law as a compile-time variant, held by the rough uniform case.
5. The steep-slope form as a compile-time variant, held by W258's cases 1 to 5; the trusted angle confirmed on the measured numbers.
6. The card's variants, held to the reference; a tile's form at load and at a bed's event; seams between forms; a steep reach's domain or its shared sub-steps.
7. The links (W255, W257), with lips opened at run time and a landing time a launch.
8. Routing on step-pool and cascade reaches between live places.
9. The owner's scene (W259), once the outlet under a head and the dam's removal as an event are grounded and built.

## Revisit when

- A prototype's uniform case on steep planes passes or fails with the mended reconstruction: choices 1 and 2 are taken again on its numbers, and choice 5's cap is lifted or kept.
- A steep-slope experiment's numbers are read (Lauber and Hager's to 50 %, Denlinger and O'Connell's 31° flume, or Maranzoni and Tomirotti's laboratory data): the trusted angle is reopened.
- The two-dimensional steep-slope form is read whole: the variant's place in the face and the cross-slope's use are fixed from the paper, not from W258's one-dimensional derivation.
- Routing on a stepped reach is measured against a live one or a measurement, and is found wrong for changes slower than its stated criterion.
