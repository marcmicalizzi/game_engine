# The procedural gait's grounding (2026-11-04)

Roadmap C60. What the walk and the run of `systems/animation/gait.h` are built from: the sources,
the numbers taken from them, how the curves were fitted and how closely, and what was left out.
The rules that follow from these numbers are on [animation](../subsystems/animation.md#the-procedural-gait)
and [apps](../subsystems/apps.md#the-procedural-gait).

## Sources

| Quantity | Source | What was taken |
|---|---|---|
| Sagittal hip, knee, ankle, walking at natural cadence | Winter, *Biomechanics and Motor Control of Human Movement*, 4th ed. (Wiley, 2009), the normative kinematics; Perry & Burnfield, *Gait Analysis: Normal and Pathological Function*, 2nd ed. (Slack, 2010), the phases | the peaks at their phases (table below) |
| Gait phases | Perry & Burnfield 2010 | initial contact 0%, loading response to 12%, mid stance to 31%, terminal stance to 50%, pre-swing to 62% (toe-off), initial swing to 75%, mid swing to 87%, terminal swing to 100% |
| Pelvis rotation, obliquity, tilt | Kadaba, Ramakrishnan & Wootten 1990, *J Orthop Res* 8:383, and Perry | amplitudes and phases (below) |
| Trunk counter-rotation | Perry | the thorax turns against the pelvis, about 3° to its 4° |
| Arm swing | Murray, Sepic & Barnard 1967, *Phys Ther* 47:272 | shoulder −24° to +8°, elbow 10° to 30°, free speed |
| Pelvis excursion | Perry; Saunders, Inman & Eberhart 1953, *J Bone Joint Surg* 35-A:543 | vertical ±2.5 cm (lowest in double support), lateral ±2 cm toward the stance limb |
| Walking stride against speed | Grieve 1968 (*Physiotherapy* 54:452), as reanalysed in [arXiv:1608.03583](https://arxiv.org/pdf/1608.03583); Grieve & Gear 1966, *Ergonomics* 9:379 | step length ∝ speed^0.42 |
| The walk's calibration | Perry & Burnfield 2010 | free walk 82 m/min (1.37 m/s), stride 1.41 m, cadence 113 ± 9 steps/min |
| Leg length | Winter 2009, Fig. 4.1 (segment proportions) | greater trochanter 0.530 and ankle 0.039 of the stature |
| Running curves and flight | Novacheck 1998, *Gait & Posture* 7:77 | the running condition (3.2 m/s): toe-off at 39%, so flight 39–50% and 89–100%; the peaks below |
| Running stride | Cavanagh & Kram 1989, *Med Sci Sports Exerc* 21:467 | stride frequency near 1.4 Hz, changing little with speed over the distance-running range; speed is gained by stride length |
| The walk-to-run transition | Thorstensson & Roberthson 1987, *Acta Physiol Scand* 131:211 | 1.88–2.2 m/s with leg length; the engine's walk (1.5 m/s) is below it and its sprint (5 m/s) far past it |

**How far the numbers were checked.** None of the books and papers named above for a curve, a
stride or a proportion has been opened, Grieve's reanalysis apart. Each was asked for on 2026-12-24:

- **Winter 2009; Perry & Burnfield 2010**: printed books, no open copy found.
- **Kadaba 1990; Novacheck 1998**: the publishers refused the fetch (403), and for Novacheck a
  repository's copy did too.
- **Saunders 1953**: no open text found.
- **Murray 1967**: the publisher's page opened and shows a rights line only; the paper needs access.
- **Cavanagh & Kram 1989**: a citation with no abstract, on the second author's university's page.

Thorstensson & Roberthson 1987, the walk-to-run transition, was not opened and not asked for that
day; `k_gait_transition_mps` (2.0, `gait.h`) carries its range, and no curve or stride reads it.

So the walk's sagittal peaks rest on one secondary source, read on 2026-11-04 ([a summary table of
sagittal ranges by phase](https://pmc.ncbi.nlm.nih.gov/articles/PMC555760/table/T3); its host asked
for a bot check on 2026-12-24): hip about 25° flexed at contact and about 10° extended in terminal
stance, knee about 20° in loading and about 60° in early swing, ankle about 10° dorsiflexed in mid
stance and about 20° plantarflexed at toe-off. The arm-swing, pelvis and running values and the two
leg proportions are those sources' figures as commonly reproduced, with no opened text behind them;
they are the numbers to check first if the walk or the run reads wrong. Grieve's exponent was
checked against the reanalysis above.

**The walk's calibration against an opened paper** (2026-12-24). Gallagher, Pollard and Porter 2010
(the United States' mining-safety research, no copyright restriction; [crouching](crouch-grounding-2026-11-17.md)
has the reference) quotes Winter's 1991 natural walk of 53 adults in its Table 1: 1.33 m/s, a stride
of 1.51 m, 105.3 steps/min. The law below gives 1.39 m there on the reference leg, 8% shorter. Both
lie inside the 113 ± 9 steps/min above; which walk is the right mean is not settled here.

**The run against two texts that cite Novacheck** (2026-12-24, both read as text; second hand, so
they pin nothing). The code is unchanged by either.

| | The page's run | Sciberras 2024, reporting Novacheck 1998 | Hanley 2021, distance runners, no speed given |
|---|---|---|---|
| knee, stance peak | 42° at 15% | about 45° | 15 to 20° more than at contact |
| knee, end of stance | 18° at 39% | about 25° | about 20° |
| knee, before and at contact | 30° at 92%, 20° at 0% | — | about 30° before landing |
| knee, swing peak | 92° | about 90° (credited to Zatsiorsky 2000) | 120 to 125° |
| greatest hip extension | at toe-off | at toe-off | — |
| pelvis turned furthest forward | **at contact (0%)** | **in mid swing, and already turned back by contact**; at contact is the walk's | — |

The last row is a difference of phase and not of size: the run's pelvis rotation (±5°, peak at 0%)
follows the walk's timing, where the paper is reported to give running another. Hanley gives a step
rate of 2.75 to 3.25 a second for distance runners, a stride frequency of 1.38 to 1.63 Hz, which
holds the 1.40 Hz near its low end. The two: C. Sciberras, master's thesis, University of Jyväskylä,
2024 (no licence seen); B. Hanley, "The Biomechanics of Distance Running", the accepted manuscript
in Leeds Beckett University's repository (CC BY-NC-ND 4.0; facts only).

## The keypoints and the fits

Each curve is a periodic shape-preserving cubic through the keypoints (zero slope at a peak,
Catmull-Rom elsewhere), sampled 400 times and fitted by least squares with five harmonics (one for
the arms, which are given by two extremes). The fit script is a PowerShell least-squares solve kept
outside the repository; its output is the table in `gait.cpp`. Residuals are the fit less the
keypoint at the keypoints, and the largest gap to the cubic anywhere.

| Curve | Keypoints (phase %, degrees) | At the keypoints | Worst vs the cubic |
|---|---|---|---|
| walk hip | 0: 25, 12: 21, 30: 6, 52: −10, 62: 0, 75: 20, 87: 28 | within 0.25 | 0.38 |
| walk knee | 0: 5, 15: 18, 40: 4, 62: 40, 73: 60, 88: 25, 97: 3 | within 1.68 (97%) | 1.98 |
| walk ankle | 0: 0, 7: −6, 30: 5, 48: 10, 62: −18, 80: 0 | within 1.18 | 1.43 |
| walk shoulder | 0: −24, 50: 8 | 0.23 | 0.23 |
| walk elbow | 0: 10, 50: 30 | 0.14 | 0.14 |
| run hip | 0: 40, 20: 20, 39: −8, 60: 20, 85: 55 | within 0.13 | 0.33 |
| run knee | 0: 20, 15: 42, 39: 18, 70: 92, 92: 30 | within 0.19 | 0.44 |
| run ankle | 0: 3, 15: 20, 45: −22, 70: 5 | within 0.16 | 0.57 |
| run shoulder | 0: −35, 50: 20 | 0.40 | 0.40 |
| run elbow | 0: 75, 50: 105 | 0.22 | 0.22 |

The walk's knee and ankle are the hardest: the knee's terminal-swing extension (from 25° at 88% to
3° at 97%) and the ankle's push-off (10° at 48% to −18° at 62%) are steeper than five harmonics
follow exactly. Both stay inside the 2° the tests hold every peak to; a sixth harmonic would halve
them and was not needed for a picture.

The pelvis and trunk, one sinusoid each (degrees; the right side's sense):

| | walk | run |
|---|---|---|
| rotation (right side forward) | ±4, peak at 0% | ±5, peak at 0% |
| obliquity (right side up) | ±4, peak at 17% | ±6, peak at 12% |
| tilt (anterior), twice a cycle | ±1.5, peaks at 45%, 95% | ±2, peaks at 30%, 80% |
| trunk relative to the pelvis | ∓7 (thorax −3 against pelvis +4) | ∓10 |
| rise, twice a cycle | ±2.5 cm, lowest at 5%, 55% | ±3.5 cm, lowest at 20%, 70% (mid stance), highest in flight |
| sway toward the stance limb | ±2 cm, right most at 30% | ±1 cm, right most at 20% |

## The stride

Walk: `stride/L = A (v / √(g L))^0.42`, with A fixed by Perry's free walk on a 0.93 m leg
(0.530 × 1.75 m): A = (1.41/0.93) / (1.37/√(9.81 × 0.93))^0.42 = 2.11. On that leg it gives 1.24 m
at 1.0 m/s (97 steps/min), 1.43 m at 1.4 m/s (117) and 1.58 m at 1.8 m/s (137) — inside the
normative adult ranges at each speed (Perry's 113 ± 9 at 1.37 m/s). The Froude form is the
dynamic-similarity argument: two bodies walk alike at the same `v/√(gL)`, so a 1.9 m body (leg
1.01 m) strides further and steps more slowly than a 1.6 m one (0.85 m) at one speed.

Run: stride = v / f with f = 1.40 Hz × √(0.93/L): 3.57 m at 5 m/s on the reference leg, 168
steps a minute.

**RiggedFigure** at its own units (the gait tests, `metres_per_unit` 1): leg 0.571, so the walk at
1.37 m/s strides 0.959 and cycles in 0.700 s (171 steps/min — a small figure walks quickly), and
the run at 3.2 m/s strides 1.79 in 0.560 s. Worn by the player at 1.8 m it is scaled about 1.24
(its standing height 1.45 through its joints), so its leg is about 0.71 m.

## Worn by the owner's base body (2026-11-04)

The male base body (r014, 23 joints that `map_joints` reads by name; the owner's file outside the
repository, never a fixture) under `view.player.walk_clip=gait`, `msvc-debug`, offscreen at
640 × 400, `--raster hw`, in the forest proof of concept's v1 world at `--time-of-day 12`; a copy of
its `walk-test.jsonl` replay with the current map, the orbit camera, V for third person at tick 20
and D held, so the body walks across the view; three marker frames 30 ticks (0.125 s, an eighth of
the cycle) apart. The summary: leg 0.952 m, walk 1.49 m stride, 0.995 s cycle, 121 steps/min at
1.5 m/s; run 3.61 m, 0.723 s, 166 steps/min at 5 m/s; 13 joints driven; 61 and 44 keys.

**It reads as a walk in the legs**: the frames show a stride — one knee bent and forward, the other
leg trailing, then the legs closing — with the body facing the way it moves and the pelvis level.
**The arms do not read as well**: the rig's rest is an A-pose, the gait swings each arm about the
body's lateral axis from that rest as the clip is defined to, so the hands swing forward and back
held out from the hips rather than hanging at the sides. Bringing the arms down to the sides first
(an adduction to a hanging rest, a per-rig rest correction) is the next refinement. A near tree's
leaves cover part of two frames. The frames were looked at and are kept in the session's scratch,
not in the repository.

## Stated simplifications

- Amplitudes fixed per band at the band's reference speed; the speed changes the stride and the
  cycle only (in life the hip's and knee's ranges grow with speed).
- No foot IK: the feet stay put because the playhead is driven by the distance walked, and only as
  far as the stride relation is right for this body; a slope, a turn or a speed far outside the
  band slides.
- No turning adjustment, no slope adjustment, no stochastic variation, no jump, no crouch.
- Forward only: every number here is of forward walking or running. What was measured of backward and
  sideways steps is on [its own page](step-direction-grounding.md) (S187); no other direction is
  generated yet (S188).
- One mean adult; no age, sex or load variation.
- The body's axes are read from the legs at rest, so a rig whose rest stance is far from upright
  swings about tilted axes.
