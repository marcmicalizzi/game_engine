# wind_field (domain)

**Purpose.** The reference for a wind that knows what stands in it (roadmap W210, W214; [ADR-0082](../adr/0082-the-wind-at-a-place-is-a-response-by-direction.md), accepted 2026-11-29): on the CPU in double, the closed forms the [grounding](../experiments/wind-among-obstacles.md) read, and the field round a set of boxes for one wind direction, whose response at a place — the mean wind along, across and up over the free wind at that height, and a factor on its gusts — is what the [design](../experiments/wind-field-proposal.md) stores per direction sector and every reader samples. It is the thing every later form of the field is held to (the content build's step, a build on the card, coarser grids, fewer sectors). It deliberately does **not** hold a scene, a tile, a sampler or a reader: nothing consumes it yet (W215 builds tiles from a scene and wires the first readers on a fixture, W216 the rest), and it has no terrain composition into the block field (the terrain's closed forms stand alone).

**Why this shape.** The fast models that give a mean wind round buildings without solving momentum are Röckle's zones made mass-consistent (QUIC-URB, URock); a CFD solve per direction is hours a block and out of reach of a session's edit, and a mass-consistent step alone has nothing that separates a flow, so it misses every lee ([the fast models](../experiments/wind-among-obstacles.md#the-fast-models)). The reference therefore takes URock's zones as its paper writes them and Sherman's variational adjustment, on a **staggered grid** (velocities on the faces, the multiplier at the centres), because there the divergence of a cell is exactly its faces' sum and the step can drive it to a stated tolerance, which a collocated grid cannot. The grid is **aligned with the wind**: a direction is built by turning the boxes into the wind's frame, so a zone's lengths are measured along and across the wind as the paper's are, and the response comes out already in the wind's frame (along, across), which is what the design stores. Gauss–Seidel with over-relaxation in one fixed order, so a build is a function of its desc alone on one toolchain (across toolchains, "Determinism" below).

**The moduli.** Gauss's precision moduli weigh how freely the step moves the wind horizontally and vertically. URock's defaults are 1 and 1. **With them the step sends a block's blocked wind through the passage beside it**: two 20 by 30 by 20 m blocks with a 10 m gap pass 1.237 of the free field's flow, where Blocken et al.'s validated simulations find at most 1.08 — the Venturi effect the measurements deny, made by the model. Raising the vertical modulus lets the blocked wind go over the roofs instead, the measured wind-blocking (2026-11-28, a scratch sweep of the two cases, not committed; msvc-debug and msvc-release give the same numbers):

| α_v / α_h | passage flow over the free field's | a cube's reattachment, H | iterations |
|---|---|---|---|
| 1 (URock) | 1.237 | 1.566 | 96 |
| 1.5 | 1.156 | 1.533 | 112 |
| 2 | 1.105 | 1.513 | 112 |
| 3 (taken) | 1.050 | 1.491 | 112 |
| 4 | 1.025 | 1.478 | 112 |

**α_v = 3 is a modulus tuned on two cases, the calibration set** — this passage and the cube — **not a source's number**: the smallest whole ratio that puts the passage inside the 1.08 bound while the cube's reattachment stays inside the spread of four LES runs. The two cases that hold it therefore cannot judge it, and they say so in their names. Sherman's moduli are tied to the air's stability in the literature that grew from his paper, which was not read tonight; W214's next leg reads it and either grounds the 3 or replaces it (and see "Two conventions", below, before comparing a number).

**Part of the tuned value is the passage's box.** The passage's domain confines the flow: two 30 by 20 m faces in a 100 by 50 m section are a 24 % frontal blockage, the sides 0.75 H from the blocks and the top at 2.5 H. Grown in a scratch sweep (2026-11-29, msvc-debug; the gap's plane and cells as the case's):

| Domain | Blockage | Flow over the free field's, α_v 1 / 3 | Along at 2 m in the gap, α_v 1 / 3 |
|---|---|---|---|
| the case's: 160 × 50 × 100 m (x, y, z) | 24 % | 1.237 / 1.050 | 1.396 / 1.098 |
| sides 2.25 times as far (z 200 m) | 12 % | 1.248 / 1.050 | 1.415 / 1.098 |
| top at 5 H (y 100 m) | 12 % | 1.244 / 1.084 | 1.406 / 1.148 |
| both | 6 % | 1.258 / 1.086 | 1.430 / 1.151 |
| both, inlet 4.5 H upwind (x 240 m) | 6 % | 1.279 / 1.087 | 1.464 / 1.152 |

So **the lid is doing part of the work**: with the top at 2.5 H the vertical modulus sends the blocked wind over the roofs and no further, and with the top at 5 H the same modulus gives 1.084 to 1.087, just past the bound the case holds at 1.050. The case keeps its domain and its bound (a check is not moved to suit a sweep), and this table is why a pass there is weaker evidence than its margin says. Beside the flow rate the source's abstract says the speed-up **is** significant at pedestrian level while the flow rate rises at most 8 % [S]; the model's along at 2 m in the gap's middle is 1.10 at α_v 3 and 1.40 at 1. Neither number is a tuning target: the vertical modulus that lowers the flow rate also lowers the pedestrian speed-up and the corner streams the grounding already says these models underestimate, which is the windy corner the owner wants.

**The held-out case** (the modulus was not chosen on it): a converging passage between two perpendicular buildings, whose flow rate Blocken, Moonen, Stathopoulos and Carmeliet (2008, *J. Eng. Mech.* 134(12); the abstract and the search's excerpts [S], the paper itself not read: its PDF and the publisher's page could not be fetched) find **below the free field's at every passage width they tried**. The case's configuration is the kind theirs is, not theirs (their dimensions and widths were not read): two long narrow slabs, 60 by 10 by 20 m, at right angles to each other and each at 45° to the wind, open upwind, leaving a gap of 20 m (one height) at their downwind ends, in a domain of 200 × 50 × 160 m at 2.5 m cells (about 25 % frontal blockage, as confining as the passage's). **The model gives 1.209 of the free field's flow through the gap at α_v 3, and 1.578 at URock's 1, where the source gives under 1.** The tuned modulus cuts the excess from 0.58 to 0.21 and does not remove it, so the modulus does not generalise to this configuration: the case is committed as **the row's open promise** (`doctest::may_fail`, its message printing both numbers), and the modulus is not retuned to pass it. The model's along at 2 m in the gap's middle is 1.14. What it waits for: the stability-dependent moduli read and converted, and the upwind-vortex and corner zones the model lacks (a converging passage's blocking is the flow turned up and round the slabs' faces, which no zone here prescribes).

**Two conventions of the moduli** (for the next leg). URock's paper writes the adjustment as u = u₀ + ½ α₁² ∂λ/∂x, the modulus squared in the numerator, which is what this code does (its HTML's equations are garbled in extraction, so the placement was read as best the text allows). The older papers in Sherman's line are said to write **u = u₀ + 1 / (2 α²) ∂λ/∂x**, the reciprocal, with the moduli named and tied to stability the other way up — **not verified** (the reader's memory, 2026-11-28; Sherman 1978 was not read). A modulus read from that literature is inverted, or its ratio α₁/α₂ inverted, before it is compared with this code's 3.

**Owned data.** None beyond a build's output (`BlockField`: the face velocities, the solid cells, the gusts' factor, what the step did). The four bytes a cell and a sector keep (`Encoded`) are defined here because the design's memory is counted in them; the **sampled format** a reader reads will be gfx's (ADR-0082 decision 3), and this module will write it.

**The encoding.** Along, across and up in steps of 1/32 over −4 to +3.97, the turbulence factor in steps of 1/64 to 3.98. The step was 1/64 over ±2 until 2026-11-29: a tall tower's foot over the free wind at 2 m reaches past 2 (a 120 m tower over ground of z₀ 1 m: −3.4 to +2.7 at the floor, solved), which the old range clamped silently. `encode` reports a clamp, and `encode_layer` encodes a build's layer and **returns the number of cells it clamped**, which a build that stores the layer reports rather than hides (that tower still clamps two cells at ±4).

**Validated at the door.** `build_block_field` refuses, with a reason in its `error` string and an empty field, a desc with no cells or a cell not over zero, z₀ not over zero, a reference height not over z₀ (the profile's normalisation would divide by zero), a grid whose arrays pass 2³² entries (the index type), a modulus not over zero, or an over-relaxation outside (0, 2); a null or empty box list is the open field, not a fault. Never an assert: W215 feeds it a scene's data.

**Invariants.** Each held by a case in `tests/wind_field_tests.cpp`. The closed forms are checked against their own formula or table: they check the code, not the model.

- A cube's cavity is Fackrell's 1.452 H as a closed form. **Calibration set**: after the step the floor's wind reattaches **1.491 H** behind it (1.454 H in the zones' field before the step), inside 1.43 to 1.72 H. That range is **the spread of four LES runs** ERCOFTAC lists about **one measurement**, Martinuzzi and Tropea's 1.612 H for a cube in a developed channel flow (not a log-law boundary layer); the model's figure is 7.5 % short of it and is the prescribed zone length surviving the solve, so the case is loose: it tests Fackrell's formula and that the step does not destroy it, not the solver's own answer.
- A street's regime is Oke's by H/W (0.3 and 0.7).
- A windbreak's lee is the extension service's table at its rows (conifer, solid fence) and the open wind under 20 % density, upwind, and past 40 heights.
- A spruce canopy's half height has exp(−1.2) of its top's wind; Taylor and Lee's crest speed-up is 2 h / L for a ridge and 1.6 h / L for a hill.
- The maximum upwind slope is positive behind a ridge, negative on its crest, less on its windward slope than its lee, and 0 on flat ground.
- The step leaves the largest divergence under its tolerance (5.0 × 10⁻⁵ against 10⁻⁴, from 1.18 in the zones' field) in 112 sweeps (the count is checked every 16, so between 97 and 112).
- **Calibration set**: a passage between two parallel blocks carries at most 1.08 of the free field's flow (1.050), over it with URock's moduli (1.237).
- **Held out, open**: a converging passage between two perpendicular slabs carries less than the free field's flow (the model: 1.209; `may_fail`).
- A build is the same bytes twice on one toolchain; a box's yaw is read (an oblong 10 by 20 m box turned a quarter stands on the cells of the same box with its sides swapped, and not on the unturned box's).
- Four bytes keep a response to a 64th and say when they clamp; a layer's clamped cells are counted (a 120 m tower over rough ground: 2; a cube: 0).
- A desc is refused with a reason where it would divide by zero or overflow the index, and a null box list is the open field.

**Choices that are the engine's** (not a source's), each to be measured or grounded again by W214's next leg: the cavity's gusts at 1.5 of the free wind's (`k_cavity_turbulence`; the urban floor's measured 22 to 48 % against the open ground's 26 % at 1.5 m bound it), falling linearly to 1 across the wake; **the wake's recovery law** `1 − (D_c / d)^1.5` with no vertical factor (URock's appendix as its HTML reads gives a different grouping, about −(1 − D_c / d)^1.5, with a vertical factor (1 − z² / H²)^1.5, after Kaplan and Dinar 1996 — both read through garbled equations, so the reference's law is marked its own until the next leg reads the equation again); **wakes of several boxes multiplying** at a point, and a cavity overriding every other zone; the **log profile held at its 2 z₀ value** below that height, so a cell nearer the ground than the roughness keeps a small positive wind where the log law has none; the windbreak's share held at its 5 H value nearer than 5 H and returned to the open wind linearly from 30 to 40 H; the displacement and cavity taking the most slowing of their boxes; **no canyon vortex of its own** (the cavity truncated by the next building stands for it; Röckle's own is too strong and symmetric by the tunnel's measure), and no rooftop or upwind-vortex zone yet. The cavity's vertical factor (1 − z² / H²)² is URock's as best its garbled HTML reads (after Kaplan and Dinar 1996), the exponent to be read again. **Not checked against a measurement**: the reversed floor wind's strength in the cavity (0.87 of the free wind at 1.25 m, 3.75 m behind the cube's face; the cavity profile's), a corner stream's strength (no corner figure was read), and the error of sixteen sectors against 64.

**Determinism.** A build is the same bytes twice in one process (a case), and **the same bytes on every toolchain** since W215 (2026-11-29), because a derived node's key names no toolchain. The C library's `cos`, `sin`, `pow` and `log` round differently in the last place on MSVC's UCRT, glibc and LLVM's libc, and `cos` and `sin` decide which cells are solid, so a last bit could move a cell between solid and open and change the field's topology. The build now turns its grid by a **sector table** (`sector_to`: the nearest doubles of cos and sin at the sixteen sectors' centres, exactly 0 and 1 on the axes; `BlockDesc::sector` replaced the free angle `to_rad`), and takes a box's yaw, its powers and its logarithms from `core/math/deterministic.h` (fdlibm's ports, the muscle line's; a power is exp(b log a), and a power of 1.5 is x √x, which IEEE rounds correctly everywhere). The tree compiles with contraction off (ADR-0035), so the rest is the same operations in the same order on every compiler. **The golden** (`the sector table and an encoded build are the same bytes everywhere`): three boxes, one yawed, sector 3, 2.5 m cells; the FNV-1a of its floor's and its 6 m layer's encoded bytes with its sweeps and its solid count (`0xf2328dde6f9e5e36`; 288 solid cells, 48 sweeps), and of every face velocity's bits (`0xf88cd9de839c3f48`), taken on MSVC and reproduced on the Linux legs (W215's hand-back names them). The faces' hash is the strict one: the encoding's 1/32 steps hide a last bit, and on MSVC the UCRT's `pow` and `log` happen to give this build the same bits as the ports (tried, 2026-11-29), so it is glibc and LLVM that the mend is for. What a build is given is the scene's boxes as the loader computes them: an instance's `yaw_deg` is turned into a rotation by the loader's own arithmetic, outside this golden.

**Public API.** `include/domain/wind_field/wind_field.h`.

**Depends on.** `base`, `containers`, `math` (its deterministic ports).

**Testing.** `tools/dev.ps1 test -Filter wind_field` (no device; a few seconds in msvc-debug). Benchmarks: `tools/dev.ps1 bench -Filter 'wind_field.*'`.

**What it costs** (`bench/wind_field_bench.cpp`, msvc-release, i9-10980XE). The first leg's bench (2026-11-28 22:10, the machine loaded: others' CPU 99 to 100 %) built only the 256 m square, 64 m high, with no apron, and its grid turned 0.3 rad did not cover its own towers' square: 102.7 ms a direction at 4 m (65,536 cells), 16 × that 1.64 s. That was a floor. The bench now builds what a tile's build would: the tile turned into the wind plus its apron (150 m upwind, five heights of its 30 m towers; 90 m each side; 30 m downwind) to twice the roofs, with the towers continuing through the apron:

2026-11-28 23:42, msvc-release; **the machine was loaded** — others' CPU up to 68 % through the run, the session locked, another session holding the GPU lock — so these are upper bounds of one state:

| Bench | Cells | Median |
|---|---|---|
| `wind_field.tile_direction/800`: one direction of a tile and its apron, 500 m square to 64 m, 8 m cells | 31,752 | 45.2 ms |
| `wind_field.tile_direction/400`: the same at 4 m cells, 60 m high | 238,140 | 411.5 ms |
| `wind_field.terrain_shelter_km2/125`: the maximum upwind slope over a km² at 8 m, sixteen directions, a 300 m search | 250,000 cell-directions | 113.6 ms |

Sixteen directions of the 4 m tile are **6.6 s**, four times the first leg's floor, and this is a city of 30 m towers: a 100 m building's reach (500 by 300 m) and roofs three times as high multiply the cells again, so **tens of seconds a tile** for a tall city is the reader's estimate, not measured. What the bench still leaves out: the terrain and the flora (none composed into the field yet), and the build's other sectors' shared work (each direction is built from nothing).

So the design's budget for a 256 m city tile (sixteen directions at 4 m in under a second of one worker) is **not met by this reference as it stands**. It is a single-threaded, unvectorised Gauss–Seidel in double; the directions are independent (sixteen workers), a red-black order would vectorise, and a multigrid or a warm start from the neighbouring sector would cut the sweeps. W215 measures it quiet and decides; W219 moves it to the card if it stays over.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | this capability stands alone |
| Component and event types | none | no visible state: a builder's input is a desc and its output a field; W215 adds the scene's opt-in |
| Tick scheduler entry | none (`k_phase` is `none`) | not a tick system: the field is derived data built off the tick |
| Render-graph passes | none | it does not draw |
| Content-build derived step | none yet | W215: per tile, keyed by the boxes, terrain and flora it reads (after a cross-toolchain golden) |
| Protocol methods | none | not needed |
| Tunables | none | a build's options are its desc, and part of the derived node's key |
| LOD policy | the design's two levels (a coarse terrain layer, fine bricks where an obstacle reaches) | designed; not built here |
| Determinism | `wind_field::k_determinism` = `derived` | presentation for the trees, the water and the ears; a function of the scene's geometry and the options alone, never read back into a hashed tick; across toolchains intended, not yet held |
| Zero cost when unused | nothing links it | no consumer; a scene with no field will hold no view (the design) |
| Tests and size table | `tests/wind_field_tests.cpp`, `tests/size_table.cpp` (`Encoded` 4 bytes, `Box` 48) | done |
| Bench | `domain/wind_field/bench/wind_field_bench.cpp` | done |
| Removal proof | `ENGINE_WITH_WIND_FIELD`, off in the minimal build | works |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_WIND_FIELD=OFF`) drops the module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else must still build and pass.
