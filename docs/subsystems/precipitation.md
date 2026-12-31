# precipitation

What falls from a scene's sky (roadmap W407, 2026-12-23): **the rain**, drawn by one frame pass, and **the overhead map** that stops it, which is the renderer's and `gfx`'s and is described here because rain is its first reader. Snow, rings on water and splashes are the row's later stages and are not here. What the rain's numbers rest on is [rain as measured](../experiments/rain-grounding.md). Nothing on this page has been timed.

**The rain is off by default.** A scene that names rain draws it only with the tunable `precipitation.rain` on (`engine-view --tunable precipitation.rain=true`); off, `engine-view` says in its log that the scene's rain is not drawn, and the scene costs what one without rain does. A host asks the tunable; a `RainPass` made by hand, as the GPU cases make theirs, does not.

A scene asks for rain in its sky:

```json
"sky": {"precipitation": {"rain": {"rate_mm_h": 10, "seed": 407, "exposure_s": 0.0166667, "sun": 0}}}
```

`rate_mm_h` is within 0 and 200 (2.5 light, 5 moderate, 10 heavy, as the American weather service's glossary names them); 0, the default, is no rain. `exposure_s` is how long a drop is drawn over, within 0.0005 and 0.1 s: the scene's and never the host's frame time, so a replay draws the same streaks. `sun` is the share of the sun that reaches the drops: 0, the default, is an overcast sky.

## Owned data

`precipitation::RainPass` owns its pipeline, one `RainParams` block (912 bytes) a view and frame slot, and a `renderer::OverheadMap`. The scene's block is a `json` field of `engine.scene.Sky` the renderer carries uninterpreted; its types are `schemas/precipitation.schema`. No drop is stored anywhere.

## The overhead map

**For each place round the eye, how high the highest thing over it stands.** `domain/gfx/overhead.h` is the format and the sampler, `shaders/overhead.slang` the same functions for a shader, and `systems/renderer/overhead_map.h` the filler. It is written for readers past the rain: wetness on a surface (W408) and snow on things (W410) ask it the same question.

| | |
|---|---|
| What a cell holds | one `u32`: the height of the highest geometry over it, signed 1/32 m steps from the map's base, and sixteen bits, one an eighth of a metre square, saying which parts of the cell are covered |
| Resolution | cells of 0.5 m, edges to 0.125 m |
| Extent | 256 × 256 cells, a torus the world wraps onto; a frame reads the 104 m square of 13 × 13 blocks of 8 m round the eye's block, so 48 m at least every way. Past it `overhead_top` says open |
| Heights in reach | 1,024 m either way of the bottom of the eye's 64 m world cell |
| Memory | 256 KB on the device, as much again a frame slot to upload from, and the CPU's copy of what it is filled from (64 MiB at the most, below) |
| Who fills it | whoever wants it: today the rain's pass, on the frame's thread, before the frame reads it |

**From any asset's geometry, by nothing but the geometry.** `build_overhead_source` keeps each mesh's cluster DAG cut at a sixteenth of a metre, positions and indices alone; an instance's triangles are walked at the sub-cells' centres, and a triangle over a place covers it whatever made it. Two things are left out by what they declare: the ground (a terrain level's instance and the scene's own terrain mesh) and a skinned body, whose rest pose is not where it stands. The copy is taken **before `GpuScene::create`**, which frees the float vertices. A scene whose copy passes the budget doubles the cut's error until it fits, and the stats say the cut that was kept; a mesh streamed by pages has no whole geometry to copy, is counted (`meshes_missing`) and never shelters.

**When.** A block of 8 m is a pure function of the scene and its place. It is filled when the eye first comes within reach and kept until the eye leaves; every block a frame can read is filled before the frame reads it, and one ring past those up to four a frame ahead of the eye. So a picture never depends on how the eye came. **The cost of a step** is therefore at the most the blocks a crossing brings in — 13 for one side, most of them filled ahead — and nothing on a frame that crosses none; a jump fills 169 at once. The instances of a scene's dynamic tail are read again when `Stats::tiles.changes` moves, and a block is filled again only when the records over it differ; reading the tail again costs its whole length.

**No reader holds a world position** ([the frame's origin](gfx.md#the-frames-origin)). `OverheadParams` (48 bytes) gives the eye's own cell in the torus, the eye's place inside that cell and the eye's height over the base, worked out in f64; a reader asks at a point in the eye's frame. A scene and its eye moved by whole world cells read the same words and get the same answers; the torus is two world cells a side, so after an odd number of them the words, and the eye's cell, stand half the torus along.

**The questions.** `overhead_covered(p, margin)`: is something more than `margin` over this point? `overhead_sheltered(p, slope, margin)`: would a drop falling with this slope have met it? The second asks over the point and then where the drop's path passed the height it found there, so a roof's upwind edge is wet as far in as the rain is driven. It does not find what stands upwind and not overhead: the lee of a wall reads wet.

## The rain

**One compute pass over the resolved, linear picture** ([frame passes](renderer.md#frame-passes)), after the medium's. Each pixel's ray walks a lattice of leaning columns round the eye to the surface the pixel shows, and composites what it meets front to back.

- **The drops** are the measured size distribution at the scene's rate, falling at the measured speed for their size, each drawn as the streak it leaves in the exposure: as wide as the drop, as long as its fall, as strong as the drop's own area spread over that. What a cell holds — a drop or none, its size, its place — is a hash of the cell, the level and the seed; how far a size has fallen is the clock times its speed, reduced in f64.
- **Four levels of columns**, 1/8 m wide in the first shell round the eye and twice as wide in each shell twice as far. A cell holds one drop at the most, so a level draws the **widest** drops of the rain, as many as fill three quarters of its cells, and the shadow of all the narrower ones is a veil over the shell. Past the last shell (about 20 m in still air, less in wind) everything is the veil, to 2 km.
- **The budget near the eye is fixed**: 32 columns in the first shell and 17 in each of the other three, 83 at the most, whatever the rate; `shell_m` is chosen so that they are certain to cross the shell whatever way the ray looks and however the rain leans. The map is asked only for a column that has a drop on the pixel, and twice a shell for the veil.
- **The wind** leans every drop alike, by the scene's wind over the median drop's speed: the session's live wind, else the sky's own at its hour. The lattice is sheared about a plane at a multiple of 8 m near the eye.
- **The light**: 0.94 of what lies ahead of the eye past the drop and 0.06 of everything round it, from the sky's ambient (the stand-in's without a sky); the sun's stated share; and every lamp that reaches the drop, by the frame's light grid.
- **Stopped by the map**: a drop, and the veil, are drawn only where `overhead_sheltered` says nothing is over them. Under a porch there is none, and beyond it there is.

### What it does not do

Each of these is a limit of this stage, stated so that a picture is read rightly:

- One lean for every size, where small drops lean further.
- Drops and veil are lit by an open sky everywhere, and lamps and the sun are not shadowed on them. Lamps do not light the veil. A lamp that throws [a picture](renderer.md#a-lamps-picture) (R459) lights the drops as if it threw none: the pass is not given the constant that reads one.
- A wall does not shelter its lee from driven rain.
- The wind is the free one, not the place's (W218); the wind's own turning moves the lattice with it.
- Looking within about a tenth of a degree of along the fall, columns are parallel to the ray and draw nothing.
- An eye crossing a height that is a multiple of 8 m in a wind changes the lattice's anchor, and the drops change places for that frame.
- The ground is never overhead, so rain falls in a cave. A static instance moved after the scene was made, and a mesh made after it, shelter where they were or not at all. A swaying tree shelters at rest, its leaf cards whole.
- Nothing drips from a crown, runs on a surface or splashes, and no surface is wet.
- The pass runs at the resolve's resolution before accumulation and reconstruction, which see streaks as noise.
- `engine-host`'s `render.*` methods register no rain.

## What a scene without rain executes

Nothing of this module's: `engine-view` reads one `json` field, finds it null, copies no geometry, and registers no pass, so there is no pipeline, buffer, image or map. What every frame of every scene now carries besides is the renderer's: the room `k_max_frame_passes` gives (`frame_pass.h`) and two more zones in the GPU timer's pool, and, on a frame that has some other frame pass, three stores into its context (the light array's address, count and grid). `precipitation: rain on a dark wall` holds the picture after the pass is gone to the bytes before it was made. The tunable `precipitation.rain` at false, its default, is a scene without rain. `view_rain_tests.cpp` in `apps/engine_view` holds both with no device: a scene that names none registers no frame pass even with the tunable on, and one that names some is taken only then.

## Determinism

A frame is a function of the scene's block, the wind, the world clock and the eye, with **no history**: the same frame is the same bytes however many frames came before, and a replay's rain is the run's. Whole world cells of translation change nothing. It is not part of the simulation, and no gameplay reads it. Across toolchains and devices no byte is promised: the CPU's table calls the C library's `exp` and `pow`.

## LOD policy

The four shells are the distance LOD; past them the veil. **Scaled down**, memory first: the map's source budget (`OverheadSourceOptions::budget_bytes`), then time by levels, whose fourth is three quarters of the reach and a fifth of the steps. Neither is a tunable yet. A machine that cannot afford the pass leaves `precipitation.rain` off and has no rain at all.

## Capability contract (ADR-0027)

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | the sky is read through the frame's `gfx::SkyParams` |
| Schema types | `engine.scene.Precipitation`, `engine.scene.Rain` | the scene's `sky.precipitation` |
| Tick scheduler entry | none | drawn, not simulated |
| Render-graph passes | the renderer's frame pass at `AfterResolve`: `overhead map` (a frame whose map changed), `rain` | every read and write declared |
| Content-build derived step | none | the map is filled at run time |
| Protocol methods | none | |
| Tunables | `precipitation.rain`, false | read when a host loads a scene |
| LOD policy | above | |

A build without it (`ENGINE_WITH_PRECIPITATION=OFF`) draws no rain, and `engine-view` says so once for a scene that names some.

## Testing

No device: `overhead_tests.cpp` in `domain/gfx` (the word, the sampler, an edge, the window, whole-cell moves, driven rain), `overhead_map_tests.cpp` in `systems/renderer` (the fill against a line up through every triangle, the same words however the eye came, a moved scene, a changing tail, what is left out) and `rain_model_tests.cpp` here (the distribution, the speeds, the drop's lobe summed over the sphere, what a level draws and its veil, the steps of a shell, the clock, the block, the two scenes' files, and that the GPU case's loaded roof shelters). On a GPU, `rain_gpu_tests.cpp`: streaks on a dark wall, the same bytes twice and none after, no allocation in a steady frame, the veil over the background no surface covers, the sun through it held to the CPU's copy of the lobe (`tests/rain_reference.h`) towards it, away from it and at 80 and 85 degrees, either side of the lobe's edge, and nothing under a roof.

Two scenes to look at: [`rain-street`](../../content/test-scenes/rain-street/README.md), a street with a porch, and [`rain-wood`](../../content/test-scenes/rain-wood/README.md).
