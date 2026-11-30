# The sward shadowed, and its shadows moving with it (G249, 2026-11-29)

**Row** G249, batch 80. **The owner's words** (2026-11-29): "with the number of grass blades, ray
tracing and shadows becomes too expensive to do naively, we removed shadows on the previous grass
for that reason, but we should try and find a solution to that, because shadowless grass doesn't
pass the realism test, and stands out. static shadows that don't move with the grass i imagine would
be the same." **What this page is**: the grounding (light inside a canopy, and what shipped), the
candidates read from it, the two built tonight behind switches that are off, their measurements, and
the plan for the rest (rows G250 to G252). It extends [grass shadows (G119)](grass-shadows-2026-10-31.md)
and [grass kinds (G235)](grass-kinds.md) (its requirement 7, "the canopy's shadow on itself at a
grazing sun") and does not repeat them. **Lands on** [renderer](../subsystems/renderer.md#the-caster-policy)
(the caster policy) and [flora](../subsystems/flora.md#grass-sward-g90).

**What the sward does today** (G119, R95, R110): never met by a light's ray (`traced = false`), drawn
into the nearest cascade only and at rest, so under `--shadows rt` it is lit and shadowless ("a
uniformly lit mat") while it takes the trees' shadows; under `--raster rt` the ray path builds its
drawn clusters every frame from their pool blocks for the picture (R110, R152), and no light's ray
meets them (their top-level mask has no caster bit).

**How the sources were read.** Web reading only, through the fetch and search tools, nothing saved.
Every figure is marked **read** (the source's own text, fetched), **abstract**, **excerpt** (a search
engine's excerpt, a lead and not a reading), **derived** (arithmetic of mine on read figures) or
**chosen** (a design value, with why). No figure below comes from code or a dataset; where code is
named its licence is named or said to be unread, and nothing is taken from it.

## 1. Light inside a canopy

**The gap law.** The probability that a ray at the sun's elevation β reaches a depth with leaf area
L above it (one side, per ground area) is `P(β) = exp(−k(β) Ω L)`, the Monsi–Saeki form of
Beer–Lambert: `k = G(β) / sin β`, G the leaves' mean projection on the plane normal to the ray, Ω the
clumping index (1 for leaves placed at random, below 1 for clumped foliage, which lets more light
through).

| Quantity | Value | Source | Status |
|---|---|---|---|
| k for a spherical leaf angle distribution | `0.5 / sin β` | Liu, Baret, Abichou and others 2021, "Importance of the description of light interception in crop growth models", *Plant Physiol.* 186:977 | read |
| k used by crop models with clumping | SUCROS/WOFOST about `0.375 / sin β`; WheatGrow about `0.42 / sin β`; 21 of 26 models a constant 0.37–0.80 (median 0.52) | Liu and others 2021 | read |
| k measured in wheat fields | 0.28–0.90, median 0.59; diffuse light 0.6 | Liu and others 2021 | read |
| Campbell's ellipsoidal distribution | `k(β, χ) = sqrt(χ² + cot² β) / (χ + 1.774 (χ + 1.182)^−0.733)`, χ the ratio of the ellipsoid's horizontal to vertical semi-axes (1 spherical, below 1 erect) | Campbell 1986 (*Agric. For. Meteorol.* 36), as given by the crop-irradiance documentation (Albasha 2020, eq. 12; a page with no licence; the formula is from its text, not its code) and the Delta-T SunScan manual (constants 1.702 / 1.12 / −0.708, the extraction garbled) | read (secondary); Campbell not read; the constants of the Albasha form chosen, since χ = 1 gives 0.5 / sin β exactly |
| χ against the mean leaf angle ᾱ | `ᾱ = 9.65 (3 + χ)^−1.65` radians (χ = 1 gives 56°); the page's own inverse is written with the symbols misordered | Campbell 1990, as in Albasha 2020, eq. 13 | read (secondary); the order checked by χ = 1 ↔ 57° and by Liu's χ ≈ 0.5 at 70° |
| χ of wheat | 1.14–2.07 at stem extension; about 0.50 at flag-leaf ligulation, mean leaf angle about 70° (erect) | Liu and others 2021 | read |
| Ω of wheat | 0.79 at 17.5 cm rows, 0.67 at 35 cm; varies up to 30 % with row and sun direction | Liu and others 2021 | read |
| k of a "grass type" canopy | about 0.3–0.5 (broad leaves 0.7–1.5) | Monsi and Saeki 1953 (English translation, *Ann. Bot.* 95:549, 2005) | excerpt |
| Ryegrass interception | 95 % of midday midsummer light at a leaf area index of 7.1 (so k ≈ ln 20 / 7.1 ≈ 0.42) | Brougham 1958, *Aust. J. Agric. Res.* | excerpt; the k derived |
| Light at the bottom of a crop, flecks aside | 3.7 % of the PAR above a wheat canopy, 2.4 % under white mustard | Kaiser, Morales and Harbinson 2018, "Fluctuating light takes crop photosynthesis on a rollercoaster ride", *Plant Physiol.* 176:977 | read |
| Grassland leaf area index | 1.71 (0.29–5.0) | Scurlock, Asner and Gower 2001 ([grass-sward.md](grass-sward.md)) | read (G90) |

**What the law gives at a grazing and a high sun** (derived, χ = 0.5 for erect grass leaves, Ω = 1;
the sward's ground bake already uses the spherical `exp(−0.5 L)`, flora.md "The ground under the
sward"):

| Sun elevation | k (χ = 0.5) | k (χ = 1) | sunlit share at L = 1 | at L = 2.5 | at L = 4 |
|---:|---:|---:|---:|---:|---:|
| 10° | 3.33 | 2.88 | 0.04 | 0.00 | 0.00 |
| 20° | 1.63 | 1.46 | 0.20 | 0.02 | 0.00 |
| 30° | 1.05 | 1.00 | 0.35 | 0.07 | 0.02 |
| 53° (the test fixture's sun) | 0.53 | 0.63 | 0.59 | 0.27 | 0.12 |
| 60° | 0.45 | 0.58 | 0.64 | 0.33 | 0.17 |

So **at a grazing sun almost no direct light reaches the lower half of a real sward**: under a leaf
area of one, 4 % at 10° and 20 % at 20°; at a high sun a third to a half. A sward lit to its base at
a low sun, as ours is under the rays, is the opposite of the real thing, which is why it reads as a
mat. An erect canopy (χ < 1) lets the high sun in deeper than a spherical one and cuts the low sun
off sooner.

**Sunflecks** (Kaiser and others 2018, read, from the studies they review): most flecks in soybean
last 1.6 s or less (79 %; Pearcy and others 1990), in wheat, maize and sunflower 1 s or less
(Peressotti and others 2001), in bean and rice 5 s or less; durum wheat had 2,606 flecks in six
hours; flecks under 1.6 s carried 6.7 % of the light in soybean and those under 10 s 33 %; a fleck's
peak never exceeded the light above the canopy. **The penumbra**: a gap has to subtend more than
about 0.5° (the sun's disc) for its fleck to reach full sun (Pearcy 1990, in Kaiser 2018, read);
below a gap-diameter-to-distance ratio of 0.01 full sun lasts under 10 % of the exposure and the lit
area spreads about sixfold, past 0.05 penumbral effects are negligible (Smith, Knapp and Reiners
1989, *Ecology* 70:1603, excerpt). So a 3 mm gap between blades makes a sharp fleck within about
0.3 m of the ground it falls on (derived: 0.003 / 0.01), and **a sward's own shadow on itself and
on its ground is sharp** at a sward's heights; the soft shadow is the trees' (a gap 10 m up).

**The flecks move with the wind.** Leaf flutter is 1–100 Hz and whole-plant sway 0.1–10 Hz (de Langre
2008; Burgess and others 2016, in Kaiser 2018, read); a 6° distortion of a wheat canopy is 7.6 cm at
its top and changed its modelled daily light interception from 7.55 to 9.33 mol m⁻² d⁻¹ (Burgess,
Retkute, Preston and others 2016, "The 4-dimensional plant", *Front. Plant Sci.* 7:1392, read); the
"windflecks" of a wheat canopy change the light by up to 40 % on a sub-second scale, against about
five minutes without wind (Burgess and others 2021, *Plant Cell Environ.* 44:3524, excerpt). **A
shadow that does not move with the blades is therefore wrong at every timescale the eye sees**: the
owner's "static shadows that don't move with the grass" is the literature's point too.

**Leaf area by height.** Nothing numeric was read: under frequent cutting the most productive ryegrass
types carried their leaf area low (Rhodes 1971, *J. Agric. Sci.* 77:283, abstract). A uniform
distribution of the canopy's leaf area over its height is the stand-in (chosen) until one is read.

## 2. What shipped, and what it cost

| Who | What it does for grass and foliage shadows | Cost | Status |
|---|---|---|---|
| Ghost of Tsushima (Wohllaib, GDC 2021) | nothing on shadows could be read; G119 and G235 have the secondary claims (impostor casters at the grass's height plus screen-space shadows) | — | session page read; slides not read |
| Horizon Zero Dawn (Sanders, GDC 2018) | casters kept apart from the visual meshes, not animated and lower in triangles; four cascades, vegetation only in cascades 0 and 1; one fixed shadow LOD a cascade, by distance | shadows about 9 % of the frame before their work, 6 % after (the transcript unclear) | an auto-generated transcript, secondary |
| Bend Studio, screen-space shadows (Days Gone, 2019; SIGGRAPH 2023) | the sun's shadow marched through the depth buffer, for the detail the maps miss | none given | read (code offered without a licence read: nothing taken) |
| Unity HDRP contact shadows | a per-light march through the depth buffer: length (m), distance fade, opacity, thickness, sample count | **0.5–1.3 ms on a base PS4 at 1080p** | read |
| Unreal contact shadows | a per-light depth-buffer march, its length a fraction of the screen (off by default), a constant sample count so a longer one is noisier; "can shadow objects that are not drawn into shadow maps" | none given | read |
| Opacity shadow maps (Kim and Neumann 2001) | opacity, not depth, accumulated along the light in planar slices, for foliage, fur and hair; the geometry drawn once a slice | none given | abstract (excerpt) |
| Deep shadow maps (Lokovic and Veach 2000) | each texel stores visibility at every depth, prefiltered | none given | abstract |
| Deep opacity maps (Yuksel and Keyser 2008) | the opacity layers follow a depth map from the light, so three layers suffice where opacity shadow maps still band at 128 and drop to "a few fps" | — | read (the project page) |
| Boulanger, Pattanaik and Bouatouch 2009 | geometry near, lit volume slices far, per-pixel lighting and shadows | — | abstract (excerpt); the thesis refused |
| GodotGrass (MIT, read) and Unity-Grass | darkening by height in the blade for occlusion; shadow mapping of the grass "a very high performance cost" | — | read; nothing taken |

**What they agree on**: nobody shipped per-blade shadows of a whole field. They keep the receiving
ground's shadow, stand a cheaper caster in for the field (HZD's separate casters, Tsushima's reported
impostors), and add a short screen-space march for the fine detail, at a cost Unity states as about a
millisecond on a 2013 console. The hair literature's lesson is that a canopy's shadow on itself is an
**opacity accumulated along the light**, which is what the gap law above is for a leaf canopy.

## 3. The candidates, read from that

| | What | Shadows | Moves with the blades | At the hand-off | On the vertex tier |
|---|---|---|---|---|---|
| **(a)** the canopy's own attenuation | the sun at a blade's point times `exp(−k(β) Ω L_above)`, the leaf area above the point from its height in the blade and the patch's canopy | blade on blade (statistically), not the ground | yes, through the point's posed height | the cards and the ground need the same law (the ground bake has the spherical one at 10°) | the same |
| **(b)** a caster for the canopy | a shell at the sward's top carrying the gap fraction as coverage, swayed by the blades' wind phase, a caster only | the ground and the lower blades, dappled | yes | its own level | in the cascades |
| **(c)** a contact shadow | the sun's line marched through the visibility buffer from a blade or the ground near the eye | blade on blade and blade on ground; **not** grass on what stands in it (a rock, a trunk or a body is no receiver, as built) | yes: the buffer is this frame's pose | none past its reach; at the near band it marches whatever is drawn, cards included (not measured) | yes: every tier has the visibility buffer |
| **(d)** blades as casters near the eye | the sward's instances inside a radius met by the lights' rays | everything the drawn blades really shadow, and only the drawn ones: a blade outside the view casts nothing (section 7) | exactly | none past the radius | nothing (no rays; the cascade at rest stands) |

**Chosen tonight: (d) and (c)**, because the reading says a sward's shadow on itself is sharp and
moves (so the real geometry near and a march through the drawn picture are both right in kind), and
both read only what the frame already has. **(a)** needs the point's height in its blade, which the
resolve does not read today (section 41's ao byte is G245's work, and the posed height is not in the
resolve's inputs); it is the one that supplies the leaf area the engine does not draw (the drawn swards
carry 1–2 % of a measured sward's, flora.md "The ground under the sward"), so it is the next row
(G250). **(b)** is a new level and a new caster set (G251).

**(d)'s chain cost, from G236's figures, before it was built**: under `--raster rt` the ray path
already builds the near sward's drawn clusters every frame for its picture (the chain 2.3 ms and
3,033 MB on the meadow at the owner's settings, G236), so the radius builds **no new structure**; what
it adds is the lights' rays meeting them — the resolve's sun rays from every pixel inside and near the
radius, and the bounce's rays (they trace with the caster bit, `gi_update.slang`). Under a rasterized
picture with traced shadows the untraced instance has no structure at all, so (d) casts nothing there
(the records pass would have to build it: G252).

## 4. What was built (behind switches, every one off)

- **(d)** `renderer.sward.caster_m` (metres, default 0): `tlas_references.slang` writes the caster bit
  into the top-level record of an instance whose flags hold the policy's untraced-at-rest pair (a
  water body is untraced with no rest pose and never takes it) and whose origin is nearer the eye
  than the radius (`gfx::TlasReferenceParams::field_caster_m`, the block 120 → 128 bytes, which is
  the push constants' guaranteed room: nothing more fits in it). Every light's ray, the bounce's
  included, then meets the clusters the ray path built from this frame's pool blocks. Only
  `--raster rt` (and the reference renderer's frame) has them. The radius is measured from each
  instance's origin, so its edge is the sward's patches (1 m cells), not a circle.
- **Which plants** (both candidates; `domain/geometry/flora_species.h`): every species whose caster
  policy is `{false, 1, true}` — fourteen, not only the sward: `sward` and `meadow`, the forest's
  `litter`, the wetland's `sedge`, `tussock`, `rush`, `reed`, `cattail` and `arrowhead`, the water's
  `water_lily` and `pond_lily`, and the alpine mats `silene_acaulis`, `saxifraga_paniculata` and
  `salix_herbacea`. On the forest staging the litter inside the radius becomes a caster for every
  light and the bounce under (d), and under (c) the litter is both a receiver and an occluder;
  lilies on water cast too. **None of this was measured with a switch on**: the staging was never
  flown with either (the one staging pair the row owed, with both off, was not flown either).
- **(c)** `renderer.sward.contact_m` (metres, default 0), `contact_steps` (16), `contact_thickness_m`
  (0.03), `contact_reach_m` (30): `sward_contact` in `visibility_resolve.slang`, multiplied into the
  sun's visibility in the shaded and the shadow views, and in nothing else (no point light's term).
  A receiver is a field-kind pixel or a terrain layer's within the reach; the march takes `steps`
  samples over the length towards the sun, each projected into this view's visibility buffer, and a
  sample behind a **field-kind** surface by more than nothing and at most the thickness takes the sun
  away (an occluder of any other kind is the rays' or the maps' already). The start is offset by a
  pixel's interleaved-gradient noise (Jimenez 2014, the constants the tree already uses in
  `display.slang`), so a miss between steps is noise and not a band. `gfx::ResolveParams` 624 → 640
  bytes on its own base; 640 → 656 joined, its row after R260's far field (batch 80).
  - **The thickness is metres of view depth at any range** (the mend of 2026-11-30). The sample's
    view depth is its clip w and the surface's is `near / d` for the depth word d, which assumes the
    renderer's projection: perspective, **infinite and reversed** (`perspective_reversed_z`), so a
    depth word is `near / w` exactly; an orthographic or finite projection would need its own
    inverse. The row first tested `gap > 1e-3 w`, a relative bias against its own surface, which a
    3 cm thickness closed entirely at 30 m and halved by 15 m, so "it ends at 30 m" was not true:
    it thinned out from about 10 m.
  - **A blade is no occluder of its own sheet** (the same mend). Seen from its dark side, a blade lit
    through itself marched behind its own sheet, and every sample whose pixel showed that sheet a
    little nearer took its sun, so backlit grass lost its translucent sun to itself. A hit whose
    point (on the sample's own line of sight, at the surface's depth) lies within the receiver's
    plane is skipped: within one pixel's width there (the depth word is the pixel centre's) or, for
    a field-kind receiver, a quarter of the thickness (7.5 mm at 3 cm; chosen so a blade's bend over
    the first steps stays inside it, and a neighbour a centimetre off the plane still shadows). This
    replaced the relative bias's other job, the ground's own pixels. Blades of the same cluster
    still shadow each other: the test is by plane, not by pair.
- **Chosen, not read** (every design value above and in section 7): the 16 steps, the 3 cm
  thickness (a few 5–8 mm blades deep, so a sample inside a blade's neighbour counts and one far
  behind it does not), the 30 m reach, the walk's 12 m radius and 0.5 m length. None is tuned; the
  walk judges them.

## 5. Measurements

**Setup.** `msvc-release` engine-view of this row's tip, RTX 5090, 3840 x 2160 `--offscreen`, the
owner's settings (`--raster rt --shadows rt`, `renderer.gi.mode=bounce`, `gi.guide` and `gi.memory`
on, `renderer.reconstruction.accumulation=on`, `renderer.shadow.micromaps=true`), flora motion on,
`--time-rate 0`. The scene is `content/test-scenes/meadow` cooked by `tools/sward-cook.ps1` (the
dense tall-fescue family, eight variants, outside the checkout) with `--terrain-far 0`; the path is a
walker's eye 1.7 m over the ground at 1.4 m/s for 20 s along the trail, looking 10 m ahead (600 frames,
the harness's three repeats); sky hours 07:00 (a low sun) and 13:00 (a high one) on the scene's day
200 at 46.5° N. The radius was 12 m and the contact 0.5 m (16 steps, 3 cm thick, 30 m reach). Each
flight under the GPU lock alone; the first load of the binary (its cold resolve compile, 330 s) was no
side. **The machine was never quiet**: other sessions' CPU 24–100 % at the flights' ends, other rows'
device tests and flights queued on the card between every flight, and **this row's own load beside
them**: its `linux-clang-debug` container build ran from 23:16 to 23:53, beside the low-sun off
flight (which ended at 23:54), and its no-driver test run from 23:53 to 00:27, beside the low-sun
(d) flight (which ended at 00:26): the pair that carries the 2.9 ms had the row's own compile under
one side and its own test run under the other. Each flight's harness state (others' CPU at its
start and end, the card's memory in use by everyone):

| Flight | others' CPU start / end | card in use start / end (MiB) |
|---|---|---|
| low sun, off | 43 % / 56 % | 9,553 / 12,040 |
| low sun, (d) | 36 % / 100 % | 9,715 / 12,207 |
| low sun, (c) | 19 % / 24 % | 9,724 / 12,214 |
| high sun, off | 33 % / 16 % | 9,582 / 12,069 |
| high sun, (d) | 18 % / 24 % | 9,580 / 12,063 |
| high sun, (c) | 18 % / 28 % | 9,564 / 12,056 |

**Every figure below is a single unpaired upper bound**: one flight a side, not interleaved, beside
the loads above.

| Flight | GPU span median / p95 (ms) | frame median (ms) | chain bytes | structures built (median) | device memory (MiB) |
|---|---:|---:|---:|---:|---:|
| low sun, off | 16.63 / 19.74 | 16.66 | 3,179 MB | 79,013 | 6,022 |
| low sun, (d) 12 m | 19.53 / 22.61 | 19.54 | 3,179 MB | 79,013 | 6,165 |
| low sun, (c) 0.5 m | 17.23 / 20.18 | 17.21 | 3,179 MB | 79,013 | 6,165 |
| high sun, off | 17.09 / 20.21 | 17.12 | 3,179 MB | 80,354 | 6,022 |
| high sun, (d) 12 m | 18.25 / 22.04 | 18.29 | 3,179 MB | 80,354 | 6,022 |
| high sun, (c) 0.5 m | 17.14 / 20.56 | 17.15 | 3,179 MB | 80,354 | 6,022 |

- **(d) costs about 2.9 ms at a low sun and 1.2 ms at a high one** on this walk (a pair, not interleaved three times: the card's
  queue gave a flight every ten minutes tonight) and **builds nothing**: the chain's bytes and its
  median structure count are the same to the byte, as the reading said. **The cost is the rays**, by
  the flights' own per-pass medians (ms, off → (d)): at the low sun the resolve 4.79 → 6.04 and the
  bounce's trace 0.79 → 2.18 (its fold 0.37 → 0.51), while the primary trace (6.77 → 6.86), the
  chain's builds (CLAS 1.92, the chain 2.35 → 2.34) and the motion pass did not move; at the high sun
  the resolve 4.80 → 5.49 and the bounce 1.09 → 1.63. That the near blades, 5–8 mm ribbons, are a
  hard case for a bounding volume hierarchy is the likely reason the rays cost that much, and is not
  measured.
- **(c) is 0.6 ms at a low sun and 0.05 ms at a high one, one pair each**, under a millisecond, so by the brief's rule it is **not a figure**
  until it is flown interleaved three times; it says the march is cheap beside (d), not how cheap.
  Per pass it is the resolve alone (4.79 → 5.12 ms at the low sun, 4.80 → 5.26 at the high one).
- **The device's +143 MiB** (6,022 → 6,165) under (d) and (c) at the low sun is **unexplained**:
  every pool and buffer the records name — the ray tracing chain (3,179,046,134 bytes in all three),
  its cache, the textures, the micromaps, the flora's pose table and tail, the time-lapse rings —
  is the same to the byte across the three low-sun flights, (c) allocates nothing, and the three
  high-sun flights read 6,022 alike. It does not follow the driver's pipeline compiles either (the
  high-sun off flight compiled for 7.9 s and read 6,022).
- **The pictures** (the last frame of each, screened for defects, not judged): with (d) the blades'
  shadows lie on the trail and the dense side darkens down into the stand; with (c) short contact
  shadows mark the trail's edges and the blades' bases, and the trail itself stays lit, because a low
  sun's shadow of a 0.5 m blade is metres long and the march is half a metre. No noise was seen at full
  frame; the owner's eye is the judge, with accumulation on.

**The forest staging pair with every switch off was not flown** (owed): the card's queue gave this row a flight about every ten minutes, and the shared-struct cases (section 6) re-queue for every device they make. What stands for it tonight: with the switches at 0 the TLAS records' mask is `instance_ray_mask`'s and the resolve's contact function returns before it reads anything, so a frame is the same work but for one comparison a record and one a sun-lit pixel; the byte comparison and the frame pair are the coordinator's to fly.

## 6. What each holds, and what is not held

- `untraced_tests.cpp`, "a field-kind instance inside renderer.sward.caster_m casts on the ray path":
  the fixture's floating cube named the sward's species casts 1,133 shadowed ground pixels at a 100 m
  radius against 0 at 0 and at 1 m (its origin is 6 m away), at most the policy-off cube's 1,249 (its
  back faces cast there too), the same structures wanted (63) and the same ids; deformed by the wave at
  two phases, 1,481 and 1,363 pixels, 290 of them different. Only where the device traces (the
  RTX 5090); the TITAN Xp's tier says unavailable.
- "renderer.sward.contact_m shadows the ground under a field-kind instance": shadows off, the ground a
  receiver: 1,557 ground pixels under the march (1,546 before the mend below), 0 with the length 0
  and 0 where the ground is no receiver, the same ids; at two phases of the wave 1,739 and 1,602, 267
  different (1,726, 1,583 and 273 before it). **The same counts
  on both tiers.**
- Each fails with its one line out (the CPU line that hands the tunable to the frame): 0 shadowed
  pixels and 0 differences in both cases.
- **The mend's cases** (2026-11-30, after an independent read), each run first on the row's own
  shaders, where the two mends' cases failed, then on the mended ones:
  - "renderer.sward.contact_m leaves a leaf's own sheet lit from either side": one two-sided leaf
    (`Caster::sheet`, a foliage material with a transmission of 0.5) alone, shadows off, the walk's
    0.5 m with 16 steps and 3 cm. The row's march took the sun from 1,109 of the backlit leaf's
    1,219 pixels and from none of the front-lit one's; mended, from none of either (all 1,219 asked, on both tiers).
  - "renderer.sward.contact_m's thickness holds at 2 m and at 29 m": the slab over a ground that
    receives, the march 2 m and 3 cm, seen from 2, 20 and 29 m with the field of view narrowed so a
    pixel is as wide on the ground at each. The row's relative bias found 610, 173 and 9 shadowed
    pixels; mended, 655, 534 and 523.
  - "renderer.sward.contact_m takes the sun and leaves the point lights": inside the contact shadow
    the stand-in point lights still change every pixel they change without it (1,557 of 1,557), and
    outside it the switch changes no byte of the shaded view. It held on the row's shaders too; no
    mutation was built to see it fail.
  - "renderer.sward.caster_m and contact_m together shadow a pixel once": where the device traces,
    the pair's shadow is the union of the two, pixel for pixel (rays 1,133, march 1,557, both 1,597,
    1,093 in both, 0 mismatched), and no lit byte moves. It held on the row's shaders too.
- The two mirrored blocks that grew (`TlasReferenceParams` 128, `ResolveParams` 656 joined) are pinned by
  `domain/gfx/tests/size_table.cpp` and read by the gfx cases `docs/ci/what-to-run.md` names: the
  records' and the shading cases ran with a driver (22 of 22 on the RTX 5090 and on the TITAN Xp tier); the rest of that list
  gave up waiting for the card tonight and is the merge's.
- **What the file costs** (`cmake/test-costs.txt`): its nine cases took 106 s on the RTX 5090 in
  `msvc-debug` (the largest, both switches at once, 27 s) and 268 s on the TITAN Xp tier, lock
  waits included (the largest 96 s, a case that only says "unavailable" there, so nearly all of it
  waiting for the card). No case is past two minutes on either, so none has a long form.
- **The resolve's heaviest module after the mend** (its `.cost`, `msvc-debug`, 02:07 with other
  rows' builds on the machine): `visibility_resolve_rt_water_terrain_stochastic` 29,981 MB and
  425 s, the next 13,116 MB; the mend adds a few lines to one function and moves neither much.
- **Not held tonight**: a patch's mean luminance against the gap law's range (section 1) on a real
  sward, which needs a sward fixture under a stated sun in the renderer's tests (G250 takes it with
  its attenuation, the case that law is for).

## 7. For the owner's walk

Cook the meadow once, outside the checkout, then open it with the candidate's line. Every root is
named, because an installed engine-view has no repository above it; `<repo>` is the checkout the
binary and the material pack come from. **The `--ddc` is the cook's own `ddc`**, where
`sward-cook.ps1` writes the meadow's terrain masks (the trail and the pond); engine-view adds its
clusters, textures and pipeline cache beside them. (The row's first text named a `ddc-engine` that
no tool makes: a first load there built the masks again, cold.)

    <repo>\tools\sward-cook.ps1 -Out $env:ENGINE_LOCAL_ROOT\sward\g249-meadow -Preset msvc-release
    <repo>\build\msvc-release\bin\engine-view --scene $env:ENGINE_LOCAL_ROOT\sward\g249-meadow\scene.json `
      --ddc $env:ENGINE_LOCAL_ROOT\sward\g249-meadow\ddc --materials <repo>\content\materials `
      --terrain-far 0 --time-of-day 7 --time-rate 0 --width 3840 --height 2160 --raster rt --shadows rt `
      --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true `
      --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true `
      --tunable renderer.flora.motion=true `
      --tunable renderer.sward.caster_m=12        # (d); or renderer.sward.contact_m=0.5 for (c)

**Run offscreen by the mend, 2026-11-30 02:22**, exactly as written above with `--offscreen --audio off --frames 60` added, the row's `msvc-release` engine-view (built before the mend's shader change) on the row's own cook, under the GPU lock: exit 0 after 765 s, of which 297 s the driver's pipeline compiles in a new derived-data root (the resolve's `visibility_resolve_rt_water_terrain`, 293 s; the owner's first load in a fresh root pays the same once). It read the cook's terrain masks ("terrain masks tiles=81", no rebuild), streamed the sward's 64 meshes from the scene's generator, and reported 64 field-kind meshes; the switch's line was taken without complaint.

**Where to stand**: on the trail at (4, 16) facing −z, at 07:00 (the sun low), once looking along the
light and once against it, then at 13:00. **What each should look like if it works**: with (d), every
blade within 12 m throws a thin sharp shadow on the trail and on the blades below it, the stand
darkens towards its base, and in a wind the shadows flicker with the blades (the windflecks of
section 1). With (c), the blades' bases and the ground right at their feet darken, a backlit blade
keeps its glow, and the shadow is short at any sun and is marched to 30 m from the eye, the same
thickness at every distance.

### What the owner will see wrong (known before the walk)

- **(d) only under `--raster rt`.** With rasterized primaries and traced shadows the untraced sward
  has no structure, so the switch does nothing there (G252); on the vertex tier and under the
  cascaded maps nothing changes either.
- **(d)'s edge is a hard step.** Inside the radius a patch casts, outside it does not, with no fade;
  the edge follows the sward's 1 m patches (the radius is measured from each instance's origin), so
  it is a ragged ring that steps as patches cross it while walking. The bounce meets the blades
  inside it too, so with `renderer.gi.memory` on the cached light near the walker carries the
  occlusion of a radius that moves with him: lag or ghosting at the ring is possible and not
  checked. Above about 21 m the far form's cards (field kind too) become casters as well.
- **(d) stops at the frame's edge.** Only the blades the camera drew are in the structure: the cull
  keeps no untraced instance as an off-screen caster (`cluster_cull.slang`, and the records pass
  refuses one too), so a blade below the bottom of the picture or beside it casts nothing. Looking
  along a low sun, the blades at the walker's feet are not drawn and their shadows, 1.4 to 2.8 m
  long for a 0.5 m blade at 07:00, are missing in a band at the bottom of the picture and cut off at
  its sides as the camera turns: the fault R54 mended for the other casters. Keeping them is a new
  mechanism (a radius in the cull's parameters, the records pass taking an untraced caster, and the
  deformed-vertex pool posing it, since the pool poses only the visible list): G252.
- **(c) under the cascaded maps** (the vertex tier, `--shadows csm`, and the far band of hybrid
  shadows) multiplies into a sun that already has the sward's **rest-pose** shadow in the nearest
  cascade, so the ground shows a static long shadow and a moving short one at once; and under
  filtered maps it darkens a penumbra's partial value again, a little.
- **(c)'s pattern is fixed to the screen.** Its start is jittered by a per-pixel noise that does not
  change from frame to frame, so the accumulation has nothing to average and the pattern slides over
  the world as the camera moves; at 4K it may show as a fine grain at the contact shadow's ends.
  R272 is the row that settles shadows under the accumulation.
- **(c) shades only grass and the ground**: a rock, a trunk or a body standing in the grass takes no
  contact shadow from it.
- **Which plants**: every `{false, 1, true}` species (section 4), the forest's litter and the
  wetland's and water's plants among them, not the meadow's grass alone.
- **What was not measured**: any switch on the forest staging; the staging pair with both off; (c)
  as an interleaved pair (section 5); the near band (21–29 m) under either; a gust's flicker; the
  bounce's memory at the ring.

**Both switches on at once** shadow a pixel once: each answer is 0 or 1 and the two are multiplied
into the sun, so a pixel either shadows is black, a pixel both shadow is black too and no darker, and
the shadow is the union of the two (held by a case, section 6).