# The trail a walker leaves in the cover (W222, 2026-11-30)

The owner, 2026-11-29, for the high graphics end: "as the player walks through the grass, it bends,
and looking back through the path the player walked, you can see the bent grass (with a limit of
course and recovery over time)", and the same for sand, snow and loose surfaces. Roadmap
[W222](../roadmap.md). This page is its grounding and the record of its first stage: **the trail
field, and the sward's pose reading it**. Prints in sand and snow are rows W237 and W238 (section 6).

## 1. What is known of grass under a foot

**Sources, each read or marked not read.**

| Source | Read | What it gives |
|---|---|---|
| Cole, D. N. (1995). Experimental trampling of vegetation. II. Predictors of resistance and resilience. *Journal of Applied Ecology* 32(1): 215–224 (the abstract on the USDA Forest Service's Treesearch page, 23582) | the abstract | 18 vegetation types in five mountain regions, 0 to 500 passes, measured 2 weeks and 1 year after; resistance follows stature, erectness and growth form, and **the most resistant plants are caespitose or matted graminoids, the least erect forbs**; tolerance (the cycle of damage and recovery) follows resilience, and the most tolerant are caespitose, matted and rosette hemicryptophytes; resistance and resilience are negatively correlated, most among graminoids |
| Cole & Bayfield (1993), the standard trampling protocol | not read (search summaries only) | the protocol's measures are relative cover two weeks and one year after a number of passes; none of its figures is used here |
| Perera et al. (2001, PNAS), on the gravitropic response of oat shoot pulvini; Chang & Kaufman (2000) | not read (PMC refused an automated reader; PNAS answered 403) | a search summary says bending starts within the first hour of being laid over and reaches 40–50° in 48 hours; **not used as a figure**, only as the order of magnitude that the recovery below is a tunable for |
| USGA Green Section Record, "Getting rid of fairway grain" | not read (403) | turf leaning one way (grain) taking 10–14 days to correct; not used |
| Monz (1999), wilderness trampling (wilderness.net) | not read (the PDF had no text layer the reader could use) | — |

**What the first stage takes from them.**

- **Grass is the resistant cover, and it is resistant because it lies down and stands up.** Cole's
  graminoids are the growth form that survives a pass best; what a walker sees behind it in a sward
  is therefore mostly blades laid over, not blades broken. The first stage models only the lean:
  no blade is removed, shortened or browned (that is damage, a later row's, and wants the sward's
  own state).
- **Which way.** A foot and a shin moving through a stand push its blades forward and down, so a
  walked strip lies **along the direction of travel**; a walked strip is read by a tracker by
  exactly that, and a turf's grain is the same physics at the scale of a mower. No source read
  tonight states it with a measurement; it is the stage's assumption, and the field stores a
  direction per cell, so a later source that says otherwise changes a stamp, not the format.
- **One pass against many.** A trampling curve is curvilinear in the number of passes (each pass
  lays a share of what still stands): the stamp is a lerp of the cell's lean towards the way of
  travel by its weight, so n passes of weight w lay `1 - (1 - w)^n` of the way down, and a pass in
  another direction turns the lean towards it.
- **Recovery has two clocks.** A blade's leaf springs back elastically within seconds to a minute
  of being released (the share `renderer.trail.rebound`, 0.35, over `rebound_s`, 30 s); what stays
  down stands up by growth at the nodes, over hours to days (`recovery_s`). **The default is 4 hours
  of the world's own time** (14,400 s): long enough that a walker looking back after any walk a
  game has sees the whole path, short enough that a session's meadow is not a maze of old paths, and
  shorter than the pulvini's hours-to-days only because a lean that never goes is the worse error in
  a game. Both ramps are linear and end, so a patch past its cover's time is **its unwalked bytes**
  (a decaying exponential never would be). Real recovery depends on the species, the temperature and
  how many passes there were; the cover's rate is one tunable tonight and a species' word later.
- **How far down.** A sward walked once lies part of the way; a path walked many times lies near
  the ground. `renderer.trail.angle` is the lean of a blade laid the whole way, 1.2 rad (69° from
  upright), and `renderer.trail.pass` the share one pass of a walker lays, 0.6.

## 2. What shipped, and what it cost them

| Source | Read | What it says |
|---|---|---|
| Barré-Brisebois, C. (2014). *Deformable Snow Rendering in Batman: Arkham Origins*. GDC 2014 (the slides on SlideShare) | the slides | a height map per snow surface, at most 512 a side or a quarter of the surface's size; prints written by rendering what touches the snow from below through an ankle-high orthographic frustum, filtered and **added into** the map in a ping-pong pair; the snow refills by **subtracting a small amount a frame** ("it's still snowing"); two surfaces updated a frame, the one under the player first; under 1.0 ms of GPU on PS3/360, 2 MB of memory (2–4 MB on PC, FP16 or FP32) |
| Feeley, S. (2019). *Interactive Wind and Vegetation in 'God of War'*. GDC 2019 (the session's page) | the page only | ground vegetation's interaction with a character, with "swaying settle"; nothing on the page about a trail or its recovery |
| Wohllaib, E. (2021). *Procedural Grass in 'Ghost of Tsushima'*. GDC 2021 | not read for this row (G119's page has its shadows) | — |
| Horizon Zero Dawn's vegetation talk (GDC) | not read (a search summary: the wind simulation is attached to the player so it is finest near them) | the player-centred window, which is this design's shape too |

**What the design takes.** A window round the player (Horizon's and Batman's), additive prints
with a refill (Batman's), and the budget a shipped title spent on it: a couple of megabytes and
well under a millisecond. Where this differs: Batman's map is rewritten by the GPU every frame
from a capture; here the CPU stamps and **the recovery is the shader's, from the clock**, so a cell
changes only when stamped and nothing walks the window each frame.

## 3. The field (`systems/renderer/trail_field.h`)

- **The cell** (`gfx::TrailCell`, 8 bytes): the lean as stamped, two snorm16 (x and z; the way the
  blades lie, its length the share of the way down), and the world clock's tick it was stamped at
  (16 ticks a second, a u32: 8.5 years before the ages wrap, and they wrap correctly). Nothing in a
  cell changes until it is stamped again.
- **The window**: `renderer.trail.cells` a side (512, a power of two) of `renderer.trail.cell_m`
  (0.25 m), so 128 m; **2 MiB on the host and 6 MiB on the card** (one region per frame slot, three).
  It keeps its centre within its middle half: a walker always has at least 32 m of trail behind
  it and at most 96 m. A walker's path is about 0.6 m wide, two to three cells, read bilinearly.
- **How it moves without a copy**: a cell's place in the ring is its lattice index modulo the side
  (the lattice is the world's, from its origin, in whole cells), so the window moves by changing its
  corner. The rows and columns that leave are cleared, and they are exactly the ones the new ground
  takes; a trail inside both windows stays in its cells, byte for byte.
- **What is authoritative**: the CPU's ring, a function of the stamps alone in their order (no
  transcendental is called; the stamp's strength uses a series for its logarithm). **The card's
  copy follows by rows**: a bit per ring row per frame slot says the row changed since the slot was
  written, and a frame copies its slot's dirty rows (a stamp touches three rows; a move of the
  window, every 32 m of walking, the whole window once per slot).
- **What a save keeps**: the window's corner, the side, the cell width and the cells with their
  ticks; not the stamps.
- **Absent free**: `renderer.trail.enabled` off (the default) does nothing; on, nothing is allocated
  until the first stamp, and the frame's trail words stay zero, so the pool pass reads none and every
  pipeline and byte is main's. When the last stamp has recovered the words are zero again.
- **Who stamps tonight**: the engine's own call, `TrailField::stamp` (a place, a radius, a
  direction, a strength, a time), which `TrailWalk` makes from a walker's ground points every
  `renderer.trail.step_m` (0.25 m) of ground covered, not every frame, with the strength that lays a
  point on its centre line to `pass` (the sum of the falloff `(1 - (d/r)^2)^2` along the centre line
  is about `(16/15) r / step` stamps' worth). The renderer feeds it the frame's walker
  (`FrameFlora::walker_feet`, engine-view's walker) and, with `renderer.trail.eye_stamps`, a frame
  with no walker feeds it its eye, which is how a `--camera-path` flight leaves a trail. A game
  module's call is a later row: the hot-reload ABI does not move tonight.

## 4. The pose (`deform.slang`, `field_vertex`)

The sward's stage reads the field at the blade's root, beside the wind: the recovered leans of the
four cells round the root, bilinear (`trail_lean`; `gfx::trail_lean` is its CPU mirror, operation
for operation). A blade lies along the lean by `angle × |lean|` about the axis `up × lean`, and **the
wind moves what stands**: the wind's angle is scaled by `1 - |lean|`. The walker's live push is added
as before. Every reader of a field's positions takes them from the pool (the three rasterizers, the
resolve, the ray tracing chain's records and G249's casters), so they all draw the trail; a field
instance the window may reach is never "at rest" in the far field's rule (`field_rests` widened by
the window). **The hand-off between levels carries it without a step**: the near form and its card
read the trail at the same roots (a distance form copies its source's roots), so a blade and its
card lie the same way by construction.

The vertex tier (no mesh shaders, no ray queries) runs the same pool pass and draws the same
trail through the vertex pipeline.

## 5. Measurements

To be filled by the flights (section 5 of the row's hand-back): the meadow, 3840 x 2160, the
owner's settings, a walker's path stamping, interleaved pairs off and on.

## 6. What it does not do yet, and the rows

- **Prints in sand** (W237): the ground's displacement under a foot, from W39's stamps and R99's
  substrate; the field's window and ring are the shape for it, with a height instead of a lean.
- **Tracks in snow** (W238): the same with a depth that compacts and a refill by snowfall
  (Batman's subtraction).
- **The far levels** (G253, if needed): the window ends at 64 m from its centre; a card level
  beyond it draws no trail.
- A body lying in the grass, a wheel, an animal: other stampers through the same call.
- The trail is in the ground plane: a blade under a bridge the walker crossed reads the bridge's
  stamps. The field has no height.
