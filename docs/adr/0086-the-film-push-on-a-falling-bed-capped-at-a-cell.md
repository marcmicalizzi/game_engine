# ADR-0086: The film's push on a falling bed is the engine's own mend, capped at one cell's width, and the hollow's outflow is held to fifty account bounds

- **Status:** Proposed
- **Date:** 2026-12-06
- **Plan references:** docs/plan/05-simulation.md §5.15 (water surfaces), docs/plan/11-performance-principles.md §11.4 (branch-free hot paths). Departs from [ADR-0084](0084-steep-water-falls-and-the-steep-slope-form.md)'s fourth choice as the owner allowed on 2026-12-04; builds on ADR-0080 (decision 11, the card is `derived`).
- **Docs touched:** `docs/experiments/steep-slope-form.md` ("The mend", "The cap"), `docs/subsystems/water_state.md` ("The step"), `docs/subsystems/water_live.md` ("The step", "Invariants"), `content/test-scenes/live-water-hollow/README.md`, `docs/roadmap.md` (W260, W264, W269, W292, W299)

## Context

ADR-0084, accepted by the owner on 2026-12-02, put the reconstruction's mend first (its fourth choice) and asked that the mend be **read whole from one published source** (Chen and Noelle 2017, or Xia and others 2017) before one is chosen. Roadmap W258 had found the reason (docs/experiments/steep-slope-form.md, §3): on a plane the reference's hydrostatic reconstruction drives a sheet thinner than the bed's fall across a cell by g h²/2 a cell where the plane drives it by g h Δz, so a thin sheet settles 64 % too deep at a slope of 0.37 and 141 % at 45° at 0.25 m cells (*derived*).

Neither published mend could be read with the tools a row may use (steep-slope-form.md, "What was read for it": the PDFs came back as compressed bytes, the publishers refused the request). Roadmap W260 derived a mend of its own instead, **the film's push**: across a face whose bed falls by Δz from the higher cell (depth h_H) to the lower (h_L), the reconstruction pushes the lower cell's water by its level wedge against a riser; the push takes the depth over the fall as the larger of that wedge and the higher cell's own film, and adds the difference to the higher cell's water, down the fall:

ΔF = g ∫₀^Δz max(0, h_H − max(0, h_L − t)) dt (steep-slope-form.md, "The push", where the closed form and its properties are derived).

It is zero at every lake at rest and every shoreline, gives a uniform sheet the plane's own g h Δz, and uses only + − × and comparisons, so the reference stays `hashed`. Held by W258's three cases (steep-slope-form.md, "The cases, before and after"): the uniform sheet at six slopes from 0.03 to 45° within 0.21 to 1.9 % of Manning's normal depth at 0.25 m (3.0 to 140 % before), the still lake on a 45° bank unmoved to the bit, and a dam break down a frictionless slope within its bounds against its own equations (failing them without the push at 30° and 45°).

Asked on 2026-12-04 whether this derived mend should go in before a published one is read, **the owner answered "Yes, take it"** (steep-slope-form.md, "The mend"). The push merged and was taken out again at the gate of 2026-12-05 (commit 027a6190f, its message): `engine_view`'s hollow case held the hollow's outflow to a hundred times its account's round-off bound, and with the push it read 117.71 against 123.457 m³, because the card took 27,306 sub-steps over the hollow's 18,000 ticks where it had taken one a tick, and the bound counts sub-steps.

The push has one known wrong case, which the row stated from the start (steep-slope-form.md, "Where the push reaches too far: a riser"): it reads the bed between two cell centres as a ramp, so at a true riser, a thin film over a face many cells high, it drives the brink's water with a force no riser exerts. 1 cm of water over a 10 m face inside one 0.25 m cell gains 6.5 m/s in one 60 Hz tick, tends to 14 m/s at the foot, and the domain's stable step falls to about 8 ms (*derived* there).

## Decision

The owner's decisions, theirs and by date; then what this record adds.

1. **The film's push is the engine's mend of the reconstruction on a falling bed**, this engine's own derivation and not a published one, departing from ADR-0084's fourth choice as the owner allowed on 2026-12-04 ("Yes, take it"). The published mends' reading stays open as roadmap W269; a published mend that does better on W258's cases replaces it, with the pins it moves stated.
2. **The push's fall is capped at one cell's width**, a face of 45°: in `film_push` the fall Δz becomes min(Δz, Δx) before anything else, in the reference (`domain/water_state`) and on the card (`water_step.slang`), the same arithmetic in the same order. Taken by the owner on 2026-12-06 as the other coordinator recommended it ("let's go with your recommendation on the W260"). Past 45° the bed between two centres is not a ramp a film follows, and the face's water past it is a link's (ADR-0084: a face past the trusted angle of 30° is a link, roadmap W255), so the push stops growing at the angle where the ramp reading is least defensible, and the riser's push to the lower cell stays the reconstruction's wedge.
3. **The hollow's account check holds its outflow to fifty account bounds**, not a hundred. The owner's decision of 2026-12-05, confirmed on 2026-12-06 ("yes 50 times is what i told them"). The reasoning put to them (roadmap W260; `live_water_view_tests.cpp`, the hollow's case): the bound counts sub-steps, and the case allows the card two a tick, where the bound is 1.63 m³ and the outflow about 72 bounds (*derived*), so a hundred held only while the card took one; the check beside it, half of the source out, is the one that says the pond sheds, and the account's drift stands some 800 times under the bound. The factor is not to be widened further without the owner.

**What the cap leaves exact, checked** (2026-12-06; the other coordinator's algebra had not been checked). On paper: a lake at rest across a face has h_L − h_H = Δz; with the cap the fall F = min(Δz, Δx) ≤ Δz, so d = h_L − h_H ≥ F and h_L ≥ d ≥ F, which makes t₁ = t₂ = F, the wedge (a² − b²)/2 with a = b, and the film h_H (F − t₂) = h_H × 0: both +0 exactly. In floating point the same holds whenever the computed d = fl(h_L − h_H) is at least F, and since fl(h_L − h_H) ≤ h_L for h_H ≥ 0, h_L ≥ F follows. So the cap keeps every rest state the uncapped push kept (F ≤ Δz makes the condition weaker), and on a riser taller than a cell it keeps it with a margin of Δz − Δx, so a lake over such a riser is held at rest even where its heights are not binary fractions and the uncapped form's d could fall an ulp short of Δz. By the case (`steep_bed_tests.cpp`, `msvc-debug`, 2026-12-06): a lake over stairs of four-cell treads in x and y, risers of 0.75 m (three cells) under a level of 2.0 m, 20 s, moved not a bit, wetted no dry tread and clamped no round-off; over risers of 0.6371 m under 1.9137 m its surface drifted 0 m and its fastest speed was 0. And on a case that was there before: the emerged lake at rest beside a bump of 2 cm cells, whose flanks fall by more than a cell, kept less round-off with the cap, its q's L2 3.69 × 10⁻³³ against 7.63 × 10⁻³³ and its fastest speed 3.72 × 10⁻³² against 1.15 × 10⁻³¹ m/s: the faces where the uncapped push's d fell an ulp short of Δz now return +0, as the paper check says.

**The cap, measured** (`msvc-debug`, MSVC, 2026-12-06; `steep_bed_tests.cpp`): a 1 cm film at rest on a plateau over a riser inside one face of 0.25 m cells gains 0.1669 m/s in its first 60 Hz tick over risers of 10 m and of 2.5 m, against a bound of 1.1 g Δt, 0.180 m/s, derived in the case (the capped push's g Δt, the dam break's own pressure across the face, 1 %, and the brink's loss of depth, 1 %); uncapped the push gives g Δt Δz/Δx, 6.5 and 1.6 m/s. The stable step after a second is 43 ms. No pinned hash of the reference moved. One held reading moved: the ledge's film (a 0.5 m ledge, five cells of 0.1 m, `moving_water_tests.cpp`) drains more slowly under the capped push, 0.00439 m³ left of 0.005 after 20 s against 0.00428, in 1,540 steps against 1,542, still under its start as the case holds.

## Consequences

- The push is part of the step on every face whose bed falls under water, in the reference and on the card, capped at a cell's width. A flat face pays one comparison of the two beds; a falling face the push's arithmetic and one more comparison (the cap).
- Ground past 45° is not driven by its own slope in the step: a film over a riser keeps the brink's speed to the capped push, g Δt a tick, and its fall down the face is the link's (W255) once links exist; until then such water reaches the foot slower than it would fall. Ground between the trusted 30° and 45° is driven as a ramp, which ADR-0084 already gives to links when they land.
- The hollow's case reads its outflow against fifty account bounds. The owner set the factor; a change of it is theirs.
- The card is held to the reference past the cap by its own case (`riser_device_tests.cpp`), since no other card case puts water on the higher side of a face that falls by more than a cell.
- **Forbidden from here on**: a push past the cap on either side; a change of the hollow's factor without the owner; calling the push a published mend.

## What it costs

- **The reference** (docs/experiments/steep-slope-form.md, "What it costs"; 2026-12-05, `msvc-release`, the bench `water_state.step` on a lumpy bed where most faces step, three runs a side interleaved on a busy machine, an upper bound): the step 18 to 25 % dearer with the push (0.505, 7.21 and 32.2 ms against 0.623, 9.04 and 37.9 ms at 64, 256 and 512 cells a side). The cap adds one comparison on a falling face and was not measured apart.
- **The card, on the hollow** (the same section; `msvc-release`, 64 × 36 offscreen, 18,000 frames, three flights a side interleaved, upper bounds): 27,306 sub-steps against 18,000; the step's zone 0.0201 against 0.0188 ms a frame at the median, 7 % more; the whole frame 0.351 against 0.347 ms, 1 %. A larger domain, a weaker card and the board's power were not measured.
- **Memory**: nothing kept.

## Revisit when

- Chen and Noelle's or Xia and others' mend is read whole (roadmap W269): compared with the push on the sheet, a lake at rest, a shoreline, a riser and W199's moving steady states, and taken if it does better.
- The friction is integrated exactly over a step (roadmap W264): the sheet's remaining error is the implicit friction's lag, so the push's held figures move with it.
- The push's branch-free form or a form that skips its arithmetic where it is zero is measured (roadmap W292): the cost above is the figure to beat.
- Links land (W255): the cap's angle is read again against the trusted angle of 30°, below which the push runs and above which a link carries the water.
- The hollow's case, or any case that counts sub-steps, fails again on the push: the factor is the owner's to set, never a reader's to widen.
