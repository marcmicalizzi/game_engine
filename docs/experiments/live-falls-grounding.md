# Falls live in the mixed tier: the grounding (W256)

(2026-12-02, roadmap W256: read and derived, nothing built, run or flown.) The owner, accepting [ADR-0083](../adr/0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md) on 2026-12-02: "it would be nice to have waterfalls be live as well which would exceed the 10% slope ceiling". This page grounds what "live" can mean for a fall: what a baked fall is made of today, which of its numbers can follow a tick, by what each kind of steep water could be carried without the two-dimensional step, and two cases with the arithmetic shown. The design and the choices for the owner are on [water_state](../subsystems/water_state.md#falls-live-in-the-mixed-tier-w256).

Every figure says what it is: **read** (with how far: the paper, an abstract, a secondary summary), **derived** (this page's arithmetic; the script and its output are kept outside the repository and every number below is reproduced in the text), or **not read**. A number already on the engine's pages is cited by page and carries that page's marking. Symbols: q the discharge a metre of lip (m²/s), d_c = (q²/g)^(1/3) the critical depth, H the drop, v_b the brink's speed, g 9.81 m/s², a tick 1/60 s of state time at a world rate of 1 ([ADR-0081](../adr/0081-a-frame-records-the-ticks-a-simulation-owes.md) decision 1; at a world rate r a tick carries r/60 s).

## What a baked fall is today, and which number of the steady solve each part takes

A fall is a **lip-to-foot pair of stations** of the steady solve wherever the bed drops three critical depths or more with a critical depth of at least 1 cm ([stream-profile](stream-profile.md#what-follows), [waterfalls](waterfalls.md#where-a-fall-is)); the profile ends at the lip in critical depth and resumes at the foot by Rand's drop. Drawn, it is S106's nappe and S108's veil ([water](../subsystems/water.md#channels)); the cooked march of S104's stages 0 and 1 is written beside the plan and not yet drawn ([waterfalls](waterfalls.md#built-stages-0-and-1)).

| part | what sets it | the steady numbers it reads |
|---|---|---|
| the brink | Rouse's 0.715 d_c at the lip, v_b = 1.40 √(g d_c), drawn down over 3 to 4 d_c ([flowing-water](flowing-water.md#the-lip-rouses-brink); read as a secondary account) | the discharge, through d_c |
| the nappe's path | a projectile from the brink, x = v_b τ, y = g τ²/2; it lands where the parabola meets the foot's level ([water](../subsystems/water.md#channels): fall time √(2H/g)) | the discharge (v_b), the drop |
| its width and thickness | the lip's width all the way down (S108); thickness q / v with v² = v_b² + 2 g s ([waterfalls](waterfalls.md#the-path)) | the discharge, the drop |
| break-up | white from 5.89 q^0.319 m (the drawn rule, S106; credited to Horeni, not opened, and the two numbers in no source read), or the scaled form 4.7 to 10.5 d_c by the lip's turbulence class (S104's cook; K = 0.77 its own fit) | the discharge, the reach above the lip |
| whether it is a fall at all | H ≥ 3 d_c and d_c ≥ 1 cm; under the first a drowned step (S103's hole), under the second wet rock | the discharge, the drop |
| the foot in a body | a `gfx::WaterPlunge` disc, radius H/4 within 1 to 8 m, speed √(2gH) ([water](../subsystems/water.md#the-plunge)); S104's design replaces the radius by R_f from the pool's depth | the drop (the disc); the discharge and the pool's depth (R_f) |
| the foot in a channel | Rand's toe: L_d = 4.30 H (d_c/H)^0.81 out, depth y_1 = 0.54 H (d_c/H)^1.275, its speed q / y_1 ([stream-profile](stream-profile.md#numbers-pinned-each-against-its-source)) | the discharge, the drop |
| the spray band, the wet face | half the drop, at most 3 m (S99's record) | the drop |
| the mist | a request to R47, density by the impact speed's square ([flowing-water](flowing-water.md#mist-a-request-to-r47)); not built | the drop, the discharge |

So **one number of the steady solve feeds every discharge-dependent part: q at the lip**. The drop, the face and the pool's depth are the ground's and stay fixed while the water lives. "Live" for a fall therefore means q at the lip becomes a function of the tick; everything else in the table follows from it by the closed forms already on the pages.

## Which steep water a live fall needs, by a property any water can be measured for

The three kinds are told apart by the flow's own numbers against the ground's, never by what made the scene:

- **A free nappe.** Where d_c / H is under about 0.5 a drop's water leaves as a free nappe (Wüthrich and Chanson 2014 as [steep-streams](steep-streams.md#the-numbers-chosen) records a search's summary), and the fall test adds H ≥ 3 d_c. The water is in the air between lip and foot: no bed lies under it, so **no two-dimensional step is ever run on the face**, whatever its slope. A free fall can be a *link* between two places where the step does run.
- **A face the water stays on.** A plane face of angle θ is struck below the lip at y_r = 3.91 d_c tan²θ ([waterfalls](waterfalls.md#the-path), derived there): higher than that, the water lands on the face and runs down it as a film whose depth and speed are Manning's on the face, d = (q n / √sin θ)^(3/5). The film is on ground of slope tan θ, 1.7 at 60°, seventeen times the ceiling, and past the 20° at which the steep-slope sources say the conventional equations depart substantially (water_state's W194 section, read as far as two abstracts). The step is not run there either: the film is a closed form of q, so a face is a link too, with a slower travel time.
- **A step-pool or cascade reach.** Montgomery and Buffington's classes by slope (step-pool 3 to 8 %, cascade above, [steep-streams](steep-streams.md#what-was-read-and-how-far), read in full for W86): ADR-0083 keeps these baked and lets them enter a live pool as a source of their solved discharge. Here the water is on the bed over tens to hundreds of metres, and a link's fixed delay is not enough: a change of discharge travels down the reach as a flood wave, slower than the water's own fall, and spreads. That is what hydrology's routing carries, below.

## Routing a discharge down baked stations

**Read.** Ponce's online notes (San Diego State University; no licence or terms statement on either page, so facts and formulas only, in this page's words): "The kinematic wave controversy" (online 2015, after 1991), read whole as text; "Muskingum-Cunge method explained" (2020), read whole as text. With the applicability criteria already read and recorded in [water-state-grounding §1](water-state-grounding.md#what-hydrology-uses-instead-three-cheaper-waves) (Ponce, Li and Simons 1978):

- **Celerity.** A flood wave travels at c = dQ/dA = β V, V the mean speed; in a hydraulically wide channel β is about 5/3 under Manning's friction and 3/2 under Chézy's (read).
- **Attenuation.** The kinematic wave does not attenuate; it may steepen or flatten. The diffusion wave attenuates with the hydraulic diffusivity **ν = q / (2 S₀)** (Hayami 1951, as Ponce gives it: read). The dynamic wave's diffusivity is ν (1 − 𝒱²), zero at the Vedernikov number 𝒱 = (β − 1) F of 1 (read), the roll waves' neutral point already on the grounding page.
- **Muskingum-Cunge.** The routing Q_{j+1}^{n+1} = C₀ Q_j^{n+1} + C₁ Q_j^n + C₂ Q_{j+1}^n with K = Δx / c and **X = ½ (1 − q / (S₀ c Δx))**, which makes the scheme's own numerical diffusion equal the physical ν (Cunge 1969, as Ponce gives it: read); it is strongly stable and converges well with a Courant number c Δt / Δx near 1 (read; no further numeric limit is stated).
- **Where each holds.** Ponce, Li and Simons' dimensionless period: kinematic for T S₀ V / d ≥ 171 (95 % after one period), diffusion for T S₀ √(g/d) ≥ 30 (read, recorded on the grounding page). Muskingum-Cunge is a diffusion-wave method, so the second is its criterion (*derived* from the two readings). Neither holds a step's plunge, a jump or a pool's backwater: the steady solve keeps those.

**β on a steep stream** (*derived*). The engine's default resistance is Ferguson's variable-power law ([stream-speed](stream-speed.md); its form, with constants from memory, on [water-obstacles](water-obstacles.md#the-approach-flows-regime)). Deep, its speed goes as R^(2/3) and β = 5/3; in water a few grains deep its speed goes as R^(3/2), so q ∝ h^(5/2) and **β = 5/2**; neither limit needs the constants. So on a step-pool reach at low flow the wave runs at 1.7 to 2.5 times the mean speed. The routing reads its rating from the baked stations themselves (their discharge against their area), so the β it uses is the solve's own, not a constant chosen here.

**A steep reach of the forest's kind** (W130's line on [steep-streams](steep-streams.md#what-a-small-flow-on-a-steep-bed-looks-like): 21 l/s a metre at a slope of 0.37, a reach-mean speed of 0.4 to 0.7 m/s, a Froude number of 0.3 to 0.9; *derived* below with the discharge held at 21 l/s a metre, so the depth is q / V, 5.2 to 3.0 cm; past 0.55 m/s that depth gives a Froude number over 0.9 and at 0.7 m/s 1.3, outside the subcritical range W130 reports, so the fast end is an edge of the range and not a reach it measured):

| | value |
|---|---|
| celerity, β 5/3 to 5/2 | 0.67 to 1.75 m/s; 100 m in 57 to 150 s |
| diffusivity ν = q / 2S₀ | 0.028 m²/s |
| kinematic holds (95 %) for changes slower than | 20 to 61 s (32 to 61 s at a Froude number up to 0.9) |
| diffusion, so Muskingum-Cunge, holds for changes slower than | 4.5 to 5.9 s (5.1 to 5.9 s up to 0.9) |
| a sine of period 10 s after 100 m (c 0.67 to 1.75 m/s) | 2 to 81 % of its amplitude left |
| the same at 30 s, 60 s, 300 s | 66 to 98 %, 90 to 99 %, over 99.6 % |
| Muskingum-Cunge at Δx 0.5 m (the stations are 0.5 to 1 m apart on a steep reach, [steep-streams](steep-streams.md#the-step-pool-form-solved-or-drawn)), c 0.67 to 1.75 | X 0.42 to 0.47; its coefficients stay non-negative only for a Courant number between 2X and 2(1 − X), 0.83 to 1.17 at the slow end and 0.94 to 1.06 at the fast, so a routing interval of 0.29 to 0.75 s of state time (17 to 45 ticks at a world rate of 1) |

**The interval is chosen a reach at a time from its wave speed, and chosen again as the discharge moves the wave speed** (the variable-parameter form; *derived*): a fixed interval over this range of c puts the Courant number at 0.67 to 1.75, where one of C₀ and C₂ is negative and the routed discharge dips or overshoots. The bound is the method's own arithmetic; Ponce's page says only that the method is strongly stable near a Courant number of 1 and sets no such limit itself. The interval is state time: a routing step is taken when that much state time has passed in the ticks' lengths, so at four times the world rate it is a quarter as many ticks and at a rate of 0 none.

So a routed reach holds what a live pool or a dam's breach upstream sends down it as long as the change takes more than about 4.5 to 6 seconds; a surge's front, which rises in a second, is carried as a diffused wave and lands smoother than the dynamic equations would bring it. For contrast, the forest's live stream itself (slope 5 × 10⁻⁴, 0.2 m deep at 0.143 m/s) would need periods over 2.4 hours for the diffusion criterion: the gentle reaches are the step's, and the steep ones are routing's best case (*derived*; the grounding page says the same in general).

## The lip as ADR-0083's critical edge

ADR-0083's fourth decision gives a live reach that drops onto a steep baked one a critical edge: the ghost at critical depth over the brink, what crosses counted. **What it imposes** (*derived*, the broad-crested relation of every open-channel text, not read for this page): the edge cell's specific energy E = h + u²/2g passes the edge at critical, d_c = 2E/3, q = √g (2E/3)^(3/2); a subcritical approach then needs no condition from outside, which is the edge table's point.

**Against the cell.** The drawdown to the brink is 3 to 4 d_c long (Rouse, by the secondary account on [flowing-water](flowing-water.md#the-lip-rouses-brink)), and over it the pressure leaves hydrostatic ([waterfalls](waterfalls.md#built-stages-0-and-1), Chanson's account read whole there). At the 0.25 m stream cell: the forest stream's 0.13 to 0.17 m is under one cell, so the edge cell stands at the critical section and the relation is what the cell sees; the tall fall's 0.67 to 0.90 m is three to four cells, which the step draws hydrostatically down to d_c at the edge, where the water stands at 0.715 d_c. So the level over the last cells is over-stated by up to 0.285 d_c: **12 mm** on the forest stream, **64 mm** on the tall fall (*derived*), while the discharge through the edge is the critical relation's. The forest stream's 12 mm is the size of ADR-0083's retirement bound there (10 to 25 mm), so the settle check must compare those cells with the baked drawdown, or leave out 4 d_c behind a critical edge.

**While the discharge changes.** The brink re-forms in about its own length over its speed, 4 d_c / v_b: 0.19 s (11 ticks) on the forest stream and 0.43 s (26 ticks) on the tall fall (*derived*). The pool behind a lip changes over a gravity wave's crossing of a tile, 7 to 13 s on the forest stream (water_state's W194 section), forty times longer: the steady relation holds there to the rounding of its own assumptions. A dam-break front rises in under a second, so for that second the relation is not the brink's; mass is still exact, because the edge counts what it passes whatever passes. **What crosses the lip in a tick is the fall's input**: the edge's sum over that tick's sub-steps, the same sum ADR-0083's ledger already keeps an edge.

## The fall as a link

**Travel time.** A free nappe leaves a level lip with no vertical speed, so its time to fall H is **√(2H/g) whatever the discharge** (*derived*): q moves where it lands, not when. Past the break-up length its drops slow towards 7 to 9 m/s ([waterfalls](waterfalls.md#break-up): Gunn and Kinzer's table there from memory), which lengthens a tall fall's time a little and depends on q only through where it breaks. A face's film runs its length at Manning's film speed, which goes as q^(2/5): **the link's delay is fixed at the solved discharge's time** (a choice; the error is the difference in travel time, a fraction of a second for the forest's faces), so the delay is a length of **state time** known at load. It is not a number of ticks: a tick carries 1/60 s times the world rate and none at a rate of 0 (ADR-0081), so the ring keeps each tick's lip sum with that tick's length and releases what has been in flight for the delay, a tick's sum split by length where the delay ends inside it. The ticks in flight then follow the rate and the delay does not; the figures in ticks below are at a world rate of 1 (a fixed count of 38 ticks would land the forest stream's fall 2.53 s of state time after it left at four times the rate, 1.89 s late, and at a rate of 0 would land water while the state stands still; *derived*).

**The water in flight** is the lip flux of the last √(2H/g) of state time: Q √(2H/g) while Q holds. It sits in no cell, so the ledger counts it as the link's own store; the link's sum is lip-in less foot-out less in flight, zero to the rounding.

**Sleeping and waking.** The baked answer of a link is its solved discharge in flight, Q_s √(2H/g). A link wakes with the tile above it already filled with that (ADR-0080's fourth decision: everything starts from the baked answer); a lower tile that wakes takes what the link delivers from that tick on. When the upper tile sleeps the link carries Q_s (today's source, ADR-0083's second decision); when the lower one sleeps the link delivers into the seam's count of that tile, as an edge's crossing does (ADR-0083's third decision). When both sleep the fall is today's baked one. At a retirement of the upper tile the lip's input returns to Q_s and the ring drains its live water within one delay, counted.

**A save** carries what ADR-0083's seventh decision does: the link's contents are `derived`, bounded by the bound in discharge times the delay, and dropped, counted, at a save; a load refills them with the solved discharge. A link of a reach whose far field is stale is saved with that reach's depth and momentum (ADR-0080's third and eighth owner's decisions).

**Determinism.** Its input is the card's edge sum, which is `derived` (ADR-0080's eleventh decision), so the link is `derived`; on one device its bytes are a function of the ticks because the delay is a fixed length of state time, the ticks' lengths are in the tick records, and the sum is the edge's fixed-order sum. A link between two sleeping tiles reads only the solve and is as `hashed` as the baked fall is.

## The foot

**Mass.** What leaves the ring at a tick enters the pool's cells under the landing segment as a source, shared over its sub-steps by their lengths, so the volume is exact. Where it lands: the projectile's x = v_b √(2H/g) from the lip (the cook's path), and Rand's L_d where the foot is a floor rather than a pool. The two part company for tall drops: 0.58 m against Rand's 0.39 m for the forest stream over 2 m, 2.96 m against 1.99 m for the tall fall (*derived*); the drop numbers there, (d_c/H)³ about 10⁻⁵, are probably below Rand's flume's (his range **not read**), so the projectile is taken.

**Momentum.** A height field carries horizontal momentum and none vertical. The jet arrives with v_b along the flow and √(2gH) down. Into a pool deeper than Rand's sequent depth y_2 = 1.66 H (d_c/H)^0.81 the horizontal part, ρ q v_b a metre, enters the cells with the mass; the vertical part becomes the plunge's roller, bubbles and spray, which no height field holds, and its energy, ρ g q H a metre less what the horizontal part keeps, is the foam's source in ADR-0080's sixth decision's terms (a jump's head loss times its flux; the plunge's is the drop). Onto a floor or a pool shallower than y_2 the floor turns the jet, and Rand's toe gives what leaves: depth y_1, speed q / y_1 along the floor (*derived* from Rand's relations as [stream-profile](stream-profile.md#sources) records them, a secondary reading of Chow's quotation).

**The toe's momentum is not the jet's** (2026-12-21, W255; this page said until then that the cells take the toe's). On a flat floor the horizontal balance between the drop's wall and the toe is q v_b + g y_p²/2 = q²/y_1 + g y_1²/2 a metre over the density (*derived*: the floor pushes only up, the air is at rest), so what the toe has over the jet's q v_b came from the water standing y_p deep behind the jet, pushing on the wall. The falling water itself carries q v_b, and that is what the cells take (the forest stream: 0.026 m³/s² of the jet against 0.099 at the toe). **Whether that is the whole of it depends on the foot's depth** (*derived*; frictionless, steady, one dimension). The step's own balance is the same equation with h_w, its own water behind the foot, where the fall has y_p.

- **Over a pool at least y_2 deep it is exact.** The tailwater sets the water behind the foot in the fall and in the step alike, so nothing is lost and nothing is counted twice; handing in q²/y_1 there would add q (v_1 − v_b) that nothing gives.
- **Over a floor, or a pool shallower than y_2, it loses about half the toe's force.** The fall raises the water behind the jet to y_p because the floor turns the jet, and nothing in a height field turns one: h_w is only what the step's own balance holds, and the run-out leaves near critical. A fall of 0.6 m³/s from a lip 2 m wide onto a floor 1 m below (q 0.3 m²/s, d_c 0.209 m, y_2 0.47 m): the jet brings 0.601 m³/s² a metre and Rand's wall gives 0.623, which is his toe's 1.250 to 2 %, 0.074 m deep at 4.08 m/s; the step is left at 0.209 m and 1.43 m/s, 0.645 m³/s², its own wall giving 0.044. Handing in q²/y_1 on a floor would count little twice (1.224 against the toe's 1.250, since a supercritical run-out leaves no water behind the foot), so the toe's branch is owed there: roadmap W377, written on 2026-12-23 as a setting that is off ("The toe's push", below). With it off a live fall onto a shallow floor runs out too slow and too deep, and a case holds by how much ([water_state](../subsystems/water_state.md#a-fall-as-a-link)).

Rand's four fits close that balance to 2 % at the example's d_c/H of 0.21 and miss it by half at the forest stream's 0.022 (0.152 of jet and wall against 0.099 at the toe), as an extrapolation under the fits' range would. v_b itself is Rouse's, q / (0.715 d_c), so that the landing's distance and its momentum use one speed; the brink's section still carries some pressure, and the control volume from the critical section to the free jet, its pressure gone, gives 1.5 v_c against that 1.399 v_c (*derived*), so the momentum handed in is 7 % under the free nappe's (0.601 against 0.645 in the example). **Rand's own range was looked for again and not found** (2026-12-21): the paper (*Proc. ASCE* 81, Paper 791, 1–13) is cited everywhere and open nowhere the search reached, and two open papers that quote it came back unreadable, so by default his toe is used for nothing the step does and his sequent depth only to say that a foot is shallow.

### The toe's push, and where his fits part

(W377, 2026-12-23. Every number here is *derived* by hand from the relations above; no source was added. The reference's cases ran 2026-12-24 and stand on the law, [water_state](../subsystems/water_state.md#a-fall-as-a-link): they show the step gives what it is asked for, not that a fall does.)

**The law.** With W the push of the water the real fall holds behind its jet, a metre of lip over the density, the fall's balance is q v_b + W = F(y_1), F(h) = q²/h + g h²/2, and the step's own, given a momentum M, is M + g h_w²/2 = F(h_out). Asking the step for the toe's force and no more is M = q v_b + max(0, W − g h_w²/2): the step's water behind the foot is part of the push, never added to it. Handing in q²/y_1, or F(y_1), and leaving the step its own pressure would count that part twice. **The sequent depth comes out of it**: the tail h_t with F(h_t) = F(y_1) is y_1's sequent depth by Bélanger, and the deep balance q v_b + g h_w²/2 = F(h_t) there gives g h_w²/2 = W, the depth at which the added term reaches zero. In the example W = 1.250 − 0.601 = 0.649, h_w = 0.364 m, and the sequent depth of 0.0735 m at 4.08 m/s is 0.464 m against Rand's y_2 of 0.468.

**Which push.** His fits give W twice over, from the toe, F(y_1) − q v_b, and from the water behind the nappe, g y_p²/2, and they agree where his balance closes:

| d_c / H | W by the toe over W by the pool | the energy lost at the foot, by the toe | by the pool | L_d over the projectile's distance |
|---|---|---|---|---|
| 0.30 | 1.11 | 0.23 | 0.30 | 1.50 |
| 0.209 (the example) | 1.04 | 0.30 | 0.33 | 1.34 |
| 0.10 | 0.89 | 0.45 | 0.36 | 1.07 |
| 0.08 | 0.84 | 0.49 | 0.37 | 0.99 |
| 0.05 | 0.74 | 0.58 | 0.36 | 0.86 |
| 0.022 (both cases below) | 0.58 | 0.70 | 0.30 | 0.67 |

The energy lost is a share of H + 1.5 d_c. For the forest stream's 2 m the toe form gives y_1 8.2 mm at 3.5 m/s and the pool form 5.4 mm at 5.3; for the tall fall 43 mm at 7.8 m/s and 28 mm at 11.9. **The fits bound themselves**: his toe stands L_d = 4.30 H (d_c/H)^0.81 from the wall and the jet comes down at 1.98 √(d_c H), and below a d_c/H of 0.082 the first is the shorter, a toe in front of the jet that makes it. The depth cannot have come down to y_1 before the jet has landed, so the four relations are not to be read together under about 0.08, which is where the two pushes part too. That is a bound from inside, not his range, which is still not read.

**Second-hand, and used past what is known of them.** The four fits are read on [stream-profile](stream-profile.md#sources), which has them from an Army manual's page quoting Chow and states no range for them. **The step applies the chosen form anyway**, at every d_c/H the link takes for a free fall, from nothing up to 1/3: no value is refused, faded or clamped for being outside the fits, and the only limit is the fall's own energy, below. Under about 0.08 it is an extrapolation, both falls of this page (0.022) with it, of an error nobody here can state: the two forms part there by 7.8 m/s against 11.9 on the tall fall, and at least one of them is wrong by some of that.

**So the push is a setting of two forms, off by default** (`water_state::FootToe`): `toe` and `pool`, with no constant tuned between them. The toe form loses more of the fall's energy the smaller d_c/H is; the pool form's loss falls again below 0.08 and would pass zero near a d_c/H of 0.0045; both are therefore held to the fall's own energy, W ≤ q (√(2gH + 3 v_c²) − v_b). **The toe form is the one to turn on first**: it makes the run-out his y_1, which the baked channel's foot already draws from ([the table above](#what-a-baked-fall-is-today-and-which-number-of-the-steady-solve-each-part-takes)), and it needs no cap. A measured toe at a d_c/H of 0.01 to 0.05 would settle it.

**Where the water lands on a floor stays the projectile's distance.** L_d is measured to where the depth has come down to y_1, past the strike (1.21 m against 0.90 m in the example, about one 0.25 m cell further), so it says where the toe is and not where the mass comes in; the step makes the difference itself. Below 0.082 it is shorter than the strike and says neither.

**Waves.** A change Δq of a fall's discharge over a time longer than a cell's crossing puts a long wave into the pool of height about Δq / c one way, Δq / 2c each way when the foot stands free of the wall, c = √(g h_pool) (*derived*, linear long-wave mass balance). The forest stream's fall going dry lowers a 1 m pool's near field by 5 to 9 mm; a surge of ten times its discharge raises it by 41 to 82 mm; the tall fall's surge into 1.5 m, 0.39 to 0.78 m, which is no longer small against the depth and is a bore, the step's business.

**Live body against baked body.** In a live pool the foot is a source with the momentum above, and its white water comes from the energy lost, carried (W193). In a baked body it stays today's plunge disc, drawn by the solved drop; a live fall landing in a sleeping body hands its water to that body's seam count and its look to the baked disc.

## The picture at the live discharge

Every drawn quantity in the first table is a closed form of q at the lip, so each follows the live q by the same formula the baked fall uses: the brink's thickness 0.715 d_c and the lip's sheet go as q^(2/3); v_b and so the landing distance as q^(1/3); the scaled break-up length as q^(2/3) (Horeni's drawn rule as q^0.319); the thickness down the fall as q / v; the mist's source by the impact speed, which hardly moves with q, so a source by that speed alone would leave mist over a dry face: it goes with the discharge broken to fines as well (S104's line source carries the discharge), and how is W257's to settle. At q equal to the solved discharge each is the baked fall's own number, so **a live fall draws what the baked one did when its discharge is the baked one** (ADR-0083's sixth decision met by construction, and testable as the same bytes).

**Towards nothing** (*derived*): under d_c = 1 cm (q = 3.1 × 10⁻³ m²/s: 11 % of the forest stream's solved discharge, 0.9 % of the tall fall's) the lip fails the fall test and the face is wet rock with no sheet; under the curtain's limit ρ q v > 2σ, about 1.4 × 10⁻⁴ m²/s at 1 m/s (0.5 % of the forest stream's; [waterfalls](waterfalls.md#the-path), from memory there), there is no sheet at all, only rivulets; at zero the face dries as the ground's store lets it (W197).

**A surge of ten times** (*derived*): d_c grows 4.6 times. The forest stream over 2 m: d_c 0.20 m, the landing 1.26 m out instead of 0.58, H/d_c from 45.8 to 9.9, still a fall; over a 1 m drop, 4.9 d_c, still one, with a third of its back standing water; a 0.5 m step would drown into a hole. The tall fall: d_c 1.04 m, landing 6.4 m out instead of 3.0, whole for 7.2 m of its 10 at the middle turbulence class. So a surge can change a fall's kind, and the draw must take the step's hole where H falls under 3 d_c.

**Rebuilt or moved.** The baked sheet is a rigid instance on purpose (S104: a deformed instance loses its cones and its cached cluster structures). A vertex's place on the path is (column, τ) and the path is a closed form of v_b and g, so the vertex stage can move it through the deformed-vertex pool the renderer already has (AGENTS.md's deformed-instance rule). **Estimate, nothing measured**: 4,096 vertices a fall at most, a few multiplies each, far under 0.01 ms a fall; the per-frame structures of a deformed instance are the larger cost and no figure for one was read, so it is **not estimated**. The alternative is a CPU re-cook of the fall's sheet when its path has moved by more than a tolerance, with its clusters and structures rebuilt: no per-frame cost while q holds, and a load-sized cost at each change.

## The two cases

| | the forest stream over a 2 m drop (chosen) | a tall fall (chosen) |
|---|---|---|
| discharge, lip width, q | 0.10 m³/s, 3.5 m, 0.0286 m²/s (the account) | 1.0 m³/s, 3 m, 0.333 m²/s |
| critical depth, brink depth, v_b | 0.044 m, 0.031 m, 0.92 m/s | 0.225 m, 0.161 m, 2.08 m/s |
| drawdown against a 0.25 m cell | 0.13 to 0.17 m, under one cell | 0.67 to 0.90 m, three to four cells |
| the brink's own time | 0.19 s, 11 ticks | 0.43 s, 26 ticks |
| speed at the foot, sheet thickness there | 6.3 m/s, 4.5 mm | 14.2 m/s, 2.3 cm |
| fall time (whole sheet), state time; ticks at a world rate of 1 | 0.64 s, **38 ticks** (10 at four times the world rate) | 1.43 s, **86 ticks** (21); broken, about 1.7 s, 102 ticks (S104's scene A) |
| landing: projectile, Rand | 0.58 m, 0.39 m | 2.96 m, 1.99 m |
| break-up: scaled 10.5 / 6.9 / 4.7 d_c; Horeni | 0.46 / 0.30 / 0.21 m; 1.9 m | 2.4 / 1.6 / 1.1 m; 4.2 m |
| water in flight | 0.064 m³ | 1.4 m³ |
| power at the foot, ρ g Q H | 2.0 kW | 98 kW |
| horizontal momentum a metre: deep pool q v_b; floor q v_1 (m³/s²) | 0.026; 0.099 | 0.69; 2.60 |
| if the lip were a face of 60° (n 0.02): strike depth, film, 8 m in | strikes 0.51 m down; 12 mm at 2.4 m/s; 3.3 s, 199 ticks | strikes 2.6 m down; 52 mm at 6.5 m/s; 1.2 s, 74 ticks |

All *derived* (the inputs: the account's stream, the pages' relations, and the tall fall's numbers chosen here). The 2 m drop is chosen inside the forest's own count of falls of one to two metres ([water](../subsystems/water.md#channels): 167 of 872 at W120's solve); the routed case is the table under "Routing".

## The sources, and how far each was read

| source | what is taken | read | licence |
|---|---|---|---|
| Ponce, "The kinematic wave controversy", online 2015 (1991) | c = β V, β 5/3 (Manning) and 3/2 (Chézy); no attenuation in the kinematic wave; ν = q / 2S₀; the dynamic diffusivity's (1 − 𝒱²) | the page, as text | no statement on the page: facts and formulas only |
| Ponce, "Muskingum-Cunge method explained", 2020 | the routing's coefficients, K = Δx / c, X = ½ (1 − q / (S₀ c Δx)); stable near a Courant number of 1 | the page, as text | no statement on the page |
| Ponce, Li and Simons 1978; Ponce's diffusion-wave note | the kinematic and diffusion criteria | as [water-state-grounding](water-state-grounding.md#what-hydrology-uses-instead-three-cheaper-waves) records (read there) | as recorded there |
| Rouse 1936; Chanson's free-overfall account | 0.715 d_c, the drawdown of 3 to 4 d_c, the pressure leaving hydrostatic | as [waterfalls](waterfalls.md#built-stages-0-and-1) records (the account read whole, Rouse not opened) | as recorded there |
| Rand 1955 by Chow | L_d, y_1, y_p, y_2 | as [stream-profile](stream-profile.md#sources) records (secondary); his data's range **not read** | as recorded there |
| Horeni 1956; Castillo's group; Ervine, Falvey and Withers 1997 | the break-up lengths | as [waterfalls](waterfalls.md#break-up) records (search summaries) | as recorded there |
| Wüthrich and Chanson 2014; Montgomery and Buffington 1997 | the nappe regime; the reach classes | as [steep-streams](steep-streams.md#what-was-read-and-how-far) records | as recorded there |
| Costabile and Maranzoni 2026; Maranzoni and Tomirotti 2022 | where the conventional equations depart | as water_state's W194 section records (two abstracts) | as recorded there |
| Cunge 1969; Hayami 1951; Seddon 1900; Lighthill and Whitham 1955 | — | **not read**: named through Ponce only | — |
| a steep-slope routing study on step-pool reaches; a measured unsteady brink | — | **not found or not read** on 2026-12-02: the routing's accuracy on a stepped bed is Ponce's criterion applied, not a measurement | — |

## The owner's choices, and the scene they ask the water to be held to (2026-12-02)

The owner's answer to the three choices on [water_state](../subsystems/water_state.md#falls-live-in-the-mixed-tier-w256), whole and as typed:

> "1) so i like a steep slope solver, possibly a constexpr branch from the normal solver, we need to see if we can accurately represent them, but that gives us the most flexibilty and possible realism to represent in potential dynamic environments.
>
> (on that i actually have an idea for a test scene once we're ready on that. a river waterfall, and a few streams, feeding into a dam basin, with a stream following after the dam to another waterfall, then a flood gates opened, first causing jets of water to erupt from the bottom of the dam, creating new waterflows, followed by a scripted dam break, which turns the feeding river into a waterfall, or at least over steep rocks, and makes the feeding waterfall height increase, and temporarily significantly increases the flow rate of the output river and waterfall, before it all settles down to calm. there should be obstacles in the output river, some already with flow around them, others that are out of the water at normal flow, but end up in the water with the massively increased flow. i think that ends up strongly exercising a lot of water mechanics all at once. future test anyways, i know we aren't there yet.)
>
> 2) b sounds fine
>
> 3) recommendation is good to start with but let's implement it in a way that it's not set in stone and we can change it if we find it's insufficient"

**What follows is the design's reading before [ADR-0084](../adr/0084-steep-water-falls-and-the-steep-slope-form.md) (accepted 2026-12-02), which is where the choices are read now**, not the owner's words:

- **Choice 1 is (c)**: a steep-slope form of the step, wanted as a compile-time variant of the normal solver, by the tree's rule for a data-selected configuration (AGENTS.md: "Data-selected dimensions (formats, modes) are compile-time variants, never tunables"; plan 11: no data-dependent branch in an inner loop): a template or `constexpr` parameter in the reference, a shader variant on the card, a tile's form chosen at load from its bed's slope, never a branch per cell. It is **to be shown accurate first** ("we need to see if we can accurately represent them"): the study is [W258](steep-slope-form.md), nothing built: on a steep bed the reference's reconstruction errs by more than the form corrects, so the reconstruction's mend comes before the form. A free nappe is in the air whatever the equations, so the links (W255, W257) are built under every reading.
- **Choice 2, "b sounds fine"**: taken as the record for (b) as the choice was put, so routing on steep reaches is acceptable to the owner. With (c) preferred, routing is **held as the fallback the study's result decides on**: where the steep form proves inaccurate or too dear, or for stretches too far to wake. That second half is our reading of three words, and the record put its own reading of them to the owner.
- **Choice 3**: (a) to start, **built so it can be changed**. The rule at a sleeping end is one policy of the link, a `tunables::Enum` (AGENTS.md: run-time parameters a system reads are tunables, read once outside hot loops) whose values are the choice's three options, read when a tile wakes or sleeps and never in the step; (a) is built first, the others when (a) proves insufficient. Nothing in a link's ring, the ledger or a save depends on which is selected, so changing it re-cooks nothing.

**The scene**, in the owner's order. "Today" names what is built or a row that is to provide it; the scene itself is W259.

| beat | what it exercises | today, or the row that is to | what no row covers yet |
|---|---|---|---|
| a river fall and a few streams into the basin | links into a live body; inflow edges | W255 (links), W251 (flux edges), W252 (areas) | — |
| the stream below the dam to its fall | a weir's spill, a critical edge at a lip, a link | W176's crest check, W251, W255, W257 | — |
| the gates open: jets from the dam's foot | water leaving an opening under a head of water | — | **an outlet under a head**: neither a critical edge nor a fall. The closed form to start from is the orifice's, Q = C_d A √(2 g h) with C_d about 0.6 for a sharp edge (Torricelli; **not read**: from memory); a gate's form is a later reading |
| the scripted break | a dam removed as an event; a dam-break wave | ADR-0080's seventh decision (an event on the world clock), its fifth (the bed a state); Stoker's and Ritter's dam breaks held by the reference and the card (W184, W175) | the break as an authored, timed change of the bed in a scene |
| the feeding river's mouth becomes a fall or steep rock as the basin drops; the feeding fall grows taller | a fall appearing where there was none; a fall's drop changing | the steep form (the study), routing as fallback | **a fall that appears or changes its drop at run time**: the solve's lip-to-foot pairs are found once, and a link's delay √(2H/g) is fixed at load; both must follow the foot's live level |
| the surge down the outlet river and its fall | a tenfold discharge through edges, a link and a reach | W251, W255, W257 (the tenfold limit), routing or the steep form | — |
| the settle to calm | tiles retiring against the baked answer | W253 | — |
| obstacles in the flow, and ones the surge reaches | a stone in the stream as a raised bed; wetting and drying | the step's wetting and drying (W184); S103's [obstacles](water-obstacles.md) as baked closed forms; W181 (bodies in the water) | **obstacles drawn by the live flow**: S103's look keys on the solved Froude number and depth, not the state's |
| the white water and the wet banks throughout | foam from energy lost; wet ground | W193, R273, W197 | — |
