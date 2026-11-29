# wind_field (domain)

**Purpose.** The reference for a wind that knows what stands in it (roadmap W210, W214; [ADR-0082](../adr/0082-the-wind-at-a-place-is-a-response-by-direction.md), proposed): on the CPU in double, the closed forms the [grounding](../experiments/wind-among-obstacles.md) read, and the field round a set of boxes for one wind direction, whose response at a place — the mean wind along, across and up over the free wind at that height, and a factor on its gusts — is what the [design](../experiments/wind-field-proposal.md) stores per direction sector and every reader samples. It is the thing every later form of the field is held to (the content build's step, a build on the card, coarser grids, fewer sectors). It deliberately does **not** hold a scene, a tile, a sampler or a reader: nothing consumes it yet (W215 builds tiles from a scene, W216 wires the first readers), and it has no terrain composition into the block field (the terrain's closed forms stand alone).

**Why this shape.** The fast models that give a mean wind round buildings without solving momentum are Röckle's zones made mass-consistent (QUIC-URB, URock); a CFD solve per direction is hours a block and out of reach of a session's edit, and a mass-consistent step alone has nothing that separates a flow, so it misses every lee ([the fast models](../experiments/wind-among-obstacles.md#the-fast-models)). The reference therefore takes URock's zones as its paper writes them and Sherman's variational adjustment, on a **staggered grid** (velocities on the faces, the multiplier at the centres), because there the divergence of a cell is exactly its faces' sum and the step can drive it to a stated tolerance, which a collocated grid cannot. The grid is **aligned with the wind**: a direction is built by turning the boxes into the wind's frame, so a zone's lengths are measured along and across the wind as the paper's are, and the response comes out already in the wind's frame (along, across), which is what the design stores. Gauss–Seidel with over-relaxation in one fixed order, so a build is a function of its desc alone.

**The moduli.** Gauss's precision moduli weigh how freely the step moves the wind horizontally and vertically. URock's defaults are 1 and 1. **With them the step sends a block's blocked wind through the passage beside it**: two 20 by 30 by 20 m blocks with a 10 m gap pass 1.237 of the free field's flow, where Blocken et al.'s validated simulations find at most 1.08 — the Venturi effect the measurements deny, made by the model. Raising the vertical modulus lets the blocked wind go over the roofs instead, the measured wind-blocking (2026-11-28, a scratch sweep of the two cases, not committed; msvc-debug and msvc-release give the same numbers):

| α_v / α_h | passage flow over the free field's | a cube's reattachment, H | iterations |
|---|---|---|---|
| 1 (URock) | 1.237 | 1.566 | 96 |
| 1.5 | 1.156 | 1.533 | 112 |
| 2 | 1.105 | 1.513 | 112 |
| 3 (taken) | 1.050 | 1.491 | 112 |
| 4 | 1.025 | 1.478 | 112 |

**α_v = 3 is taken: a calibration on these two cases, not a source's number**, the smallest whole ratio that puts the passage inside the measured bound while the cube's reattachment stays inside the measured range (1.43 to 1.72 H about Martinuzzi and Tropea's 1.612). Sherman's moduli are tied to the air's stability in the literature that grew from his paper, which was not read tonight; W214's next leg reads it and either grounds the 3 or replaces it. A case holds both: the passage under 1.08 at 3, over it at 1.

**Owned data.** None beyond a build's output (`BlockField`: the face velocities, the solid cells, the gusts' factor, what the step did). The four bytes a cell and a sector keep (`Encoded`) are defined here because the design's memory is counted in them.

**Invariants.** Each held by a case in `tests/wind_field_tests.cpp`:

- A cube's cavity is Fackrell's 1.452 H as a closed form, and after the step the floor's wind reattaches **1.491 H** behind it (1.454 H in the zones' field before the step), inside the measured range.
- A street's regime is Oke's by H/W (0.3 and 0.7).
- A windbreak's lee is the extension service's table at its rows (conifer, solid fence) and the open wind under 20 % density, upwind, and past 40 heights.
- A spruce canopy's half height has exp(−1.2) of its top's wind; Taylor and Lee's crest speed-up is 2 h / L for a ridge and 1.6 h / L for a hill.
- The maximum upwind slope is positive behind a ridge, negative on its crest, less on its windward slope than its lee, and 0 on flat ground.
- The step leaves the largest divergence under its tolerance (5.0 × 10⁻⁵ against 10⁻⁴, from 1.18 in the zones' field) in 112 sweeps.
- A passage between two parallel blocks carries at most 1.08 of the free field's flow (1.050).
- A build is the same bytes twice; a box's yaw is read (a cube turned a quarter stands on the same cells).
- Four bytes keep a response to a 128th and clamp at their ends.

**Choices that are the engine's** (not a source's), each to be measured or grounded again by W214's next leg: the cavity's gusts at 1.5 of the free wind's (`k_cavity_turbulence`; the urban floor's measured 22 to 48 % against the open ground's 26 % at 1.5 m bound it), falling linearly to 1 across the wake; a cavity overriding every other zone at a point and wakes multiplying; the windbreak's share held at its 5 H value nearer than 5 H and returned to the open wind linearly from 30 to 40 H; the displacement and cavity taking the most slowing of their boxes; **no canyon vortex of its own** (the cavity truncated by the next building stands for it; Röckle's own is too strong and symmetric by the tunnel's measure), and no rooftop or upwind-vortex zone yet. **Not checked against a measurement**: the reversed floor wind's strength in the cavity (0.87 of the free wind at 1.25 m, 3.75 m behind the cube's face; the cavity profile's), a corner stream's strength (no corner figure was read), and the error of sixteen sectors against 64.

**Public API.** `include/domain/wind_field/wind_field.h`.

**Depends on.** `base`, `containers`, `math`.

**Testing.** `tools/dev.ps1 test -Filter wind_field` (no device; about three seconds in msvc-debug). Benchmarks: `tools/dev.ps1 bench -Filter 'wind_field.*'`.

**What it costs** (`bench/wind_field_bench.cpp`, msvc-release, i9-10980XE, 2026-11-28 22:10; **the machine was loaded** — others' CPU 99 to 100 % through the run, the session locked, another row holding the GPU lock — so these are upper bounds of one state):

| Bench | Cells | Median |
|---|---|---|
| `wind_field.block_direction/800`: one direction of a 256 m square with nine 30 m towers, 8 m cells | 8,192 | 10.7 ms |
| `wind_field.block_direction/400`: the same at 4 m cells | 65,536 | 102.7 ms |
| `wind_field.terrain_shelter_km2/125`: the maximum upwind slope over a km² at 8 m, sixteen directions, a 300 m search | 250,000 cell-directions | 132.5 ms |

So the design's budget for a 256 m city tile (sixteen directions at 4 m in under a second of one worker) is **not met by this reference as it stands**: 16 × 102.7 ms is 1.64 s on a loaded machine. It is a single-threaded, unvectorised Gauss–Seidel in double; the directions are independent (sixteen workers), a red-black order would vectorise, and a multigrid or a warm start from the neighbouring sector would cut the sweeps. W215 measures it quiet and decides.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | this capability stands alone |
| Component and event types | none | no visible state: a builder's input is a desc and its output a field; W215 adds the scene's opt-in |
| Tick scheduler entry | none (`k_phase` is `none`) | not a tick system: the field is derived data built off the tick |
| Render-graph passes | none | it does not draw |
| Content-build derived step | none yet | W215: per tile, keyed by the boxes, terrain and flora it reads |
| Protocol methods | none | not needed |
| Tunables | none | a build's options are its desc, and part of the derived node's key |
| LOD policy | the design's two levels (a coarse terrain layer, fine bricks where an obstacle reaches) | designed; not built here |
| Determinism | `wind_field::k_determinism` = `derived` | presentation for the trees, the water and the ears; a function of the scene's geometry and the options alone, never read back into a hashed tick |
| Zero cost when unused | nothing links it | no consumer; a scene with no field will hold no view (the design) |
| Tests and size table | `tests/wind_field_tests.cpp`, `tests/size_table.cpp` (`Encoded` 4 bytes, `Box` 48) | done |
| Bench | `domain/wind_field/bench/wind_field_bench.cpp` | done |
| Removal proof | `ENGINE_WITH_WIND_FIELD`, off in the minimal build | works |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_WIND_FIELD=OFF`) drops the module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else must still build and pass.
