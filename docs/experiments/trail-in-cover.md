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

**What the first stage takes from them, and what it does not.** One ecological source was read,
**Cole (1995), by its abstract only**, and it measures **relative cover two weeks and a year after
trampling**, not how far a blade leans or how fast it stands up: it grounds the choice of what to
model (grass is the cover that survives passes best, so what a walker leaves in a sward is mostly
blades laid over rather than removed) and **none of the model's constants**. That grass survives
*because* it lies down and stands up again is this page's inference, not Cole's finding. The first
stage models only the lean: no blade is removed, shortened or browned (that is damage, a later
row's, and wants the sward's own state).

| Constant | Value | Where it comes from | What a read source would settle |
|---|---|---|---|
| The lean lies along the way of travel | — | **chosen** (a tracker's and a mown turf's grain are the picture; no source read measures it) | the direction of lodging under a foot, and how much a sideways step turns it |
| One pass against many: n passes of weight w lay `1 - (1 - w)^n` | — | **chosen for its shape**; Cole's abstract says trampling's response is curvilinear in passes, for cover loss, not lean | the lean after 1, 25, 75 passes |
| `renderer.trail.pass` | 0.6 of the way down a pass | **chosen for feel** | the lean after one pass |
| `renderer.trail.angle` | 1.2 rad (69° from upright) laid the whole way | **chosen for feel**, within the cull's padding (section 4) | how flat a lodged stand lies |
| `renderer.trail.rebound` | 0.35 springs back | **chosen for feel** (unverified: no source read gives an elastic share) | the elastic share of a laid leaf |
| `renderer.trail.rebound_s` | 30 s | **chosen for feel** (unverified) | how fast that share springs back |
| `renderer.trail.recovery_s` | 4 h of world time | **a game's choice**: long enough that a walker looking back sees the whole path, short enough that a session's meadow is not a maze; the pulvini's response (Perera et al.) was **not read** and is not used | the time a laid stand takes to stand, by species and temperature |
| `renderer.trail.radius_m` (an eye's stamp) | 0.3 m, a strip about 0.6 m wide | **chosen for feel** (a stride's width; a walker's stamps take its capsule's radius) | a walked strip's width in a sward |
| `renderer.trail.cell_m`, `renderer.trail.cells` | 0.25 m, 512 a side (128 m) | **chosen within the budget**: two to three cells across a strip, 2 MiB a copy (section 3); Batman's 512 a side is the shipped precedent | — |

Row **G254** is the work of grounding these in read sources (the trampling and lodging literature)
and re-pinning the defaults to them.

- **Recovery has two clocks** in the model: a share that springs back over `rebound_s`, and the
  rest over `recovery_s`. Both ramps are linear and end, so a patch past its cover's time is **its
  unwalked bytes** (a decaying exponential never would be). Real recovery depends on the species,
  the temperature and how many passes there were; the cover's rate is one tunable tonight and a
  species' word later.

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
  (0.25 m), so 128 m. It keeps its centre within its middle half: a walker always has at least 32 m
  of trail behind it and at most 96 m. A walker's path is about 0.6 m wide, two to three cells, read
  bilinearly.
- **What is resident where** (at the defaults, and nothing of it until the first stamp): the CPU's
  ring, **2 MiB** of host memory, authoritative; **6 MiB device-local** on the card, one 2 MiB region
  per frame slot (three), which the pool pass reads; and **6 MiB host-visible staging** in system
  memory, a region per slot, which the rows go up through. The cells the shader reads are never in
  host memory: a blade's four reads are the card's own memory.
- **How the card's copy follows**: a bit per ring row per frame slot says the row changed since the
  slot was written. A frame writes its slot's dirty rows into the slot's staging and copies them,
  runs of neighbouring rows as one region, into the slot's device region in the "trail upload"
  transfer pass before the pool pass (no buffer made in a frame: the copies' list is reserved at
  the first stamp). **What a stamp moves**: a stamp of 0.3 m touches three rows of 4 KiB (512 cells),
  12 KiB, and each slot takes it once, so 36 KiB over three frames; walking at 1.4 m/s stamps about
  six times a second. A move of the window (every 32 m of walking) clears 129 rows or columns: up to
  516 KiB a slot for rows, and for columns every row that held a lean. The first upload after the
  first stamp is the whole ring, 2 MiB a slot. On a frame that copies, the device buffer is taken as
  last read everywhere, so the copy waits for the frame in flight whose motion pool still reads its
  slot's region (the record upload's rule). Since R419 the region is the frame's place's and not
  its slot's, and since R423 the rows a recording took are dirty again unless the queue accepted
  that recording ([renderer](../subsystems/renderer.md#the-frames-place)).
- **How it moves without a copy**: a cell's place in the ring is its lattice index modulo the side
  (the lattice is the world's, from its origin, in whole cells), so the window moves by changing its
  corner. The rows and columns that leave are cleared, and they are exactly the ones the new ground
  takes; a trail inside both windows stays in its cells, byte for byte. **The clear pops**: the
  cleared lines are 32 to 96 m behind the walker, and the blades there stand up in one frame
  (`trail_lean` has no fade towards the window's edge; a fade is a later step of G253).
- **What is authoritative, and what is not deterministic**: the CPU's ring is a function of the
  stamps alone in their order (no transcendental is called; the stamp's strength uses a series for
  its logarithm). **The list of stamps is not a function of the walk alone**: a walker's stamps fall
  along the chords between the positions the frames sampled and take the frame's world time, so a
  curved walk replayed at another frame rate writes other bytes.
- **Who owns it**: the renderer's `GpuScene` (`TrailState`). It is lost on a scene reload and a
  device re-create, a second host does not see it, and **nothing saves it**: a save would keep the
  window's corner, the side, the cell width and the cells with their ticks, but no save is written
  tonight. Moving it to a world or sim seam, beside W39's stamps from hosts, is W39's.
- **The switch and the tunables are read once, at the load** (`TrailState::arm`, from
  `GpuScene`'s upload): `renderer.trail.enabled` chooses the shader modules and the padding for the
  session, and `angle`, `pass`, `rebound`, `rebound_s`, `recovery_s`, `radius_m`, `step_m`,
  `cell_m` and `cells` are fixed then. A change in a running session takes a reload. Only
  `renderer.trail.eye_stamps` is read each frame.
- **Absent free**: with `renderer.trail.enabled` off at the load (the default) the pool pass, its
  allocator and the chain's records run **the base's modules, byte for byte** (section 5 has the
  hashes): the trail's read and its block words are compiled only into the `_trail` variants
  (`deform_trail`, `deform_alloc_trail`, `clas_records_trail`, `FIELD_TRAIL`), as the resolve's
  `_water` and `_terrain` modules are made from one source. On, nothing is allocated until the
  first stamp, and when the last stamp has recovered the block's words are zero again. **On, a
  field is posed every frame** while any stamp has not recovered (`field_moving`), up to 4 h of world
  time after the last step, even in a calm scene and far from the trail: the rest test keeps out
  only instances the window may reach, so the instances past it still rest, but those inside it are
  posed whether or not a stamped cell is near them (the review's S8; the stamped cells' bounding box
  would narrow it, not done tonight).
- **Who stamps tonight**: the engine's own call, `TrailField::stamp` (a place, a radius, a
  direction, a strength, a time), which `TrailWalk` makes from a walker's ground points every
  `renderer.trail.step_m` (0.25 m) of ground covered, not every frame, with the strength that lays a
  point on its centre line to `pass` (the sum of the falloff `(1 - (d/r)^2)^2` along the centre line
  is about `(16/15) r / step` stamps' worth). The renderer feeds it the frame's walker
  (`FrameFlora::walker_feet`, engine-view's walker) **while its feet are on the ground**
  (`FrameFlora::walker_grounded`; a jump is no chord), and, with `renderer.trail.eye_stamps`, a frame
  with no walker feeds it its eye, which is how a `--camera-path` flight leaves a trail. A game
  module's call is a later row (W39's): the hot-reload ABI does not move tonight.

## 4. The pose (`deform.slang`, `field_vertex`)

The sward's stage reads the field at the blade's root, beside the wind: the recovered leans of the
four cells round the root, bilinear (`trail_lean`; `gfx::trail_lean` is its CPU mirror, operation
for operation). A blade lies along the lean by `angle × |lean|` about the axis `up × lean`, and **the
wind moves what stands**: the wind's angle is scaled by `1 - |lean|`. The walker's live push is added
as before. Every reader of a field's positions takes them from the pool (the three rasterizers, the
resolve, the ray tracing chain's records and G249's casters), so they all draw the trail; a field
instance the window may reach is never "at rest" in the far field's rule (`field_rests` widened by
the window).

**The padding holds a laid blade** (the review's M2). A field blade's spheres are padded by its
rung's most turn, `compliance × load × 2.0`: at the calm rung 0.8 rad for a compliance of 0.20 and
0.48 rad for 0.12. The trail turns a blade by up to `angle` (1.2 rad, 1.5 through the tunable) and
takes the wind's share down by what it lays, so the turn is at most the larger of the two. With the
trail on at the load, every field mesh's padding at the trail's angle is measured beside its calm
one (`flora_padding_at_angle`, the same sum with every part's turn the angle) and a field
instance's record carries the larger (`GpuScene::flora_padding_of`), so the frustum, the Hi-Z, the
cascades' cut and the ray tracing chain keep a laid blade. **The cut is not changed by it**: while
the trail is on the LOD spheres take the calm rung's padding (R206's `sway_lod`, "a storm's padding
is the culling's, not the cut's"), so a session with the trail on and nothing stamped selects the
same clusters as one with it off.

**The hand-off between levels does not carry it the same way.** The near form and its card read the
trail at the same roots, but a card's bake group bends as one, about the group's root, so a group
reads one lean where its blades read several: they agree in the way they lie, not blade for blade.
G236's hand-off count with a trail laid has not been run (owed on the W222 row). **On a slope the
blades can lie into the ground**: the lean is about world up, so walking up a slope steeper than
about 21° lays a blade below the surface on the uphill side; the meadow is flat, and the limit is
stated rather than clamped tonight.

The vertex tier (no mesh shaders, no ray queries) runs the same pool pass and draws the same
trail through the vertex pipeline.

## 5. Measurements

**What holds it** (`systems/renderer/tests/trail_field_tests.cpp`). On the CPU: no stamp allocates
nothing and writes no word; the same stamps write the same bytes; a line stamped twice across a
patch lays all 180 roots on it by at least `pass x angle` (0.72 rad) within 5° of the way of travel,
and leaves all 968 roots outside it at an exact zero; at the cover's time the frame's words are zero
and every root reads none; the window moved past its middle half keeps all 13 roots' leans to the
bit; a walker stamps 28 times over 7.09 m at 60 and at 30 frames a second. On the card, two sward
patches 3 m apart, a line stamped across the first: 206 of its 278 pixels move (ids and depth), 0 of
its neighbour's 186, **the same counts on the RTX 5090 (rasterized and traced) and the TITAN Xp
tier** (its vertex pipeline; it has no traced path); nothing stamped draws the switch-off bytes;
after the cover's time, the unwalked bytes again; the field 32 KiB on the host, 96 KiB device-local
and 96 KiB of staging at the case's 64 cells. With the line that hands the trail to the frame taken out the case
fails (0 of 202 pixels move, 0 bytes on the card). It takes 30 s in `msvc-debug` with its lock
wait, 14 s on the TITAN Xp tier.
**The mend's cases** (2026-12-01, the review's M1 and M2 and the coordinator's decisions; RTX 5090,
`msvc-debug`). **The switch off is the base's modules**: `deform`, `deform_alloc` and
`clas_records` built from this tree with the switch's text compiled out are byte for byte the
SPIR-V the base's text compiles to with the same slangc and arguments (SHA-256 prefixes, base and
tip: `deform` EFFB211A1BE893F7 both, `deform_alloc` E37AC17945B12289 both, `clas_records`
FDF0C21FB08C7B6A both; the `_trail` variants B946E6D79C9B8B40, FFF4431B4F98D05C, DDD53BCA84D304A2).
Their compiles (`.cost`): `deform` 333 MB and 1.8 s, `deform_trail` 356 MB and 1.9 s,
`deform_alloc` 286 MB and 0.9 s, `deform_alloc_trail` 286 MB and 0.8 s, `clas_records` 324 MB and
1.4 s, `clas_records_trail` 297 MB and 1.6 s; all under the heavy line, so no row in
`cmake/shader-costs.txt`. The `_trail` pipelines' register counts were not read. **Culling keeps a
laid blade**: twenty patches across the frame's left edge, every blade laid the whole way into the
picture at 1.5 rad, against the same scene with its spheres padded by 100 m: 0 pixels differ
rasterized, and 0 in id or depth with traced shadows (the colour differs in 4,563 pixels there, and
in 3,919 with nothing laid: the reference's own off-screen cut shades the picture). **With the
trail's padding taken out the case still reads 0**: on this sward the calm rung's padding, or the
clusters' own spheres, already hold a blade laid at 1.5 rad, so the case is the identity's check
here and not the padding's proof; a field of stiffer blades, whose calm padding is under the
trail's, is the case that would fail without it (owed on the W222 row). **The frame loop with the trail on**: a
walker (`FrameFlora::walker`, the owner's path) crossing twelve patches, stamping as it goes, the
window moving in the counted half: 0 engine allocations and 0 device buffers on the frame's
thread over 120 frames, as with the trail off. **Whole cells**: the patches, the camera and the
stamps moved 2 and 1,000 world cells draw the same bytes as at home. The same counts on the TITAN
Xp tier (`ENGINE_GFX_TEST_DEVICE=titanxp`: the vertex pipeline, no traced shadows). The trail's
cases take 53 s in `msvc-debug` with their lock wait.

**Flights** (2026-11-30 22:55 to 00:07; RTX 5090; this row's `msvc-release` engine-view, offscreen,
the cooked meadow `g249-meadow` with `--terrain-far 0`, 3840 x 2160, `--raster rt --shadows rt`, the
bounce with its guide and memory, accumulation, micromaps, flora motion, `--time-of-day 7
--time-rate 0`; a 25 s path at 1.4 m/s flown three times a flight after 60 frames of warm-up, 2,253
frames; "on" is `renderer.trail.enabled=true renderer.trail.eye_stamps=true`; three pairs flown
interleaved, each flight under its own lock after a 10 to 15 minute wait in the card's line; board
power by `nvidia-smi` every ~0.6 s over the measured frames, which is another instrument than the
owner's meter on the cable). **Never quiet**: others' CPU 18 to 98 % at the flights' ends, and this
row's own no-driver test run beside the first pair. **The path is flawed for the picture and sound
for the cost**: its eye stood 2 to 3.6 m too high (the ground read in the wrong unit) and walked
the meadow's bare authored path, so its stamps laid almost no grass, but every blade in the window
read the field (the cost does not depend on where the stamps fall).

| Pair | GPU span median / p95, off (ms) | on (ms) | board W median, off / on |
|---|---|---|---|
| 1 | 16.91 / 18.74 | 17.08 / 18.77 | 410 / 409 |
| 2 | 16.60 / 18.43 | 17.01 / 18.50 | 418 / 410 |
| 3 | 16.98 / 18.55 | 16.63 / 18.45 | 410 / 420 |

The three differences are +0.17, +0.41 and -0.35 ms: **the read costs nothing this machine can
tell from its noise on this scene**, an upper bound of a few tenths of a millisecond, at the same
board power. The device's local memory read 5,497 or 5,640 MiB with either setting (the +143 MiB
G249 also saw, unexplained there and not this row's). **These pairs were flown before the mend**: the
read sat behind a uniform branch in every module, so their "off" was not the base's modules, and
the cells were host-visible, read across the bus; with the mend the off side is the base's bytes
(above) and the cells are device-local, and no pair has been flown since. The field at the
defaults: 2 MiB on the host, 6 MiB device-local and 6 MiB of host-visible staging, and nothing
until the first stamp.

**Through the grass** (00:13 to 00:19, the same settings, a walker's eye 1.7 m over the ground along
x = 10 from z = 38 to 10, then turned to look back from (10.6, 10)): one more pair, flown once a
side, **18.79 / 20.54 ms off and 19.09 / 21.02 on, 396 and 392 W**: +0.3 ms, an upper bound under a
millisecond and not a figure by the rule (one pair). The last frames' pictures differ by more than 8
of 255 in 1.86 M of their 8.29 M pixels: **a solid band along the walked line**, and a sparse
speckle over the rest of the field that two runs of the same setting also show (the shading's
run-to-run noise). Looking back, the laid blades lie towards the viewer, so the band reads to the eye
as a darker, flatter strip rather than as blades seen lying; the owner's eye is the judge.
**Shader cost**: the mend's paragraph above; none of the resolve's modules includes the changed
files.

## 6. For the owner's walk

Turn it on with `--tunable renderer.trail.enabled=true` on the meadow; the coordinator fills the
two roots (`<materials root>`, an absolute path to the material sets; `<meadow ddc>`, the cooked
meadow's derived-data root) and `<bin>`, the installed binaries:

    <bin>\engine-view --scene $env:ENGINE_LOCAL_ROOT\sward\g249-meadow\scene.json `
      --ddc <meadow ddc> --materials <materials root> `
      --terrain-far 0 --time-of-day 7 --time-rate 0 --width 3840 --height 2160 --raster rt --shadows rt `
      --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true `
      --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true `
      --tunable renderer.flora.motion=true --tunable renderer.trail.enabled=true

**Walk it interactively**: enter the walker as engine-view's walk mode does, and the walker's
feet stamp as they go (`FrameFlora`'s walker; no `eye_stamps` needed). **Where**: off the authored
path, in the tall stand east of it (x about 10, z from 38 down to 10). **Where to look from**: turn
and look back along the walked line, then step a few metres to the side of it and look across it.
Blades laid along the way lie **towards a viewer looking back**, so from straight behind the strip
reads faint, as a darker, flatter band; from the side, the blades are seen lying. **What to look
for**: a strip about 0.6 m wide whose blades lie along the way walked, the wind moving the blades
beside it more than those in it, the strip unchanged when the window moves (walk on 32 m and come
back), and the blades springing back by about a third within half a minute.

**What will look wrong, and is known**:
- **The 64 m window**: the trail ends 32 to 96 m behind the walker, and **pops** upright there in
  one frame when the window moves (every 32 m of walking).
- **A bridge's stamps reach the ground under it**: the field is in the ground plane, with no height.
- **Baked card groups bend as one**: a card level's group of blades lies as one lean.
- **The far levels are untouched**: past the near forms, the card levels and the far field draw no
  trail (G253).
- **A slope steeper than about 21°** walked uphill lays blades into the ground.
- **The recovery is not visible in a session**: the rest takes 4 h of world time, and a change to
  `renderer.trail.recovery_s` takes effect only at the load (pass it on the command line).
- Not in this stage: prints in sand and snow, what a body or a wheel leaves, a blade's damage (a
  trail never browns or thins).

## 7. What it does not do yet, and the rows

- **Prints in sand** (W237): the ground's displacement under a foot, from W39's stamps and R99's
  substrate; the field's window and ring are the shape for it, with a height instead of a lean.
- **Tracks in snow** (W238): the same with a depth that compacts and a refill by snowfall
  (Batman's subtraction).
- **The far levels** (G253, if needed): the window ends at 64 m from its centre; a card level
  beyond it draws no trail, and the window's edge has no fade.
- **The constants grounded** (G254): section 1's table, re-pinned to read sources.
- A body lying in the grass, a wheel, an animal: other stampers through the same call.
- The trail is in the ground plane: a blade under a bridge the walker crossed reads the bridge's
  stamps. The field has no height.
