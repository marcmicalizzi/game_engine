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
| k of a "grass type" canopy | about 0.3–0.5 (broad leaves 0.7–1.5) | Monsi and Saeki 1953 (English translation, *Ann. Bot.* 95:549, 2005) | excerpt; refused 2026-12-24 (sign-in, bot check) |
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
## 8. What the sward's shadows cost

**Row** G268, batch 85 (2026-12-05). **The owner** (2026-12-04, after walking G237's meadow with
both switches on): "the 237 with shadows looks good, there's a bit of trailing with the
accumulation, but the shadows help a lot. performance is obviously going to be the hard one on that
with so many shadows." The look is accepted; this section is the cost, by pass, and the first cut.

**Setup.** Batch 84's gated `engine-view` (e8400412) copied out, RTX 5090, 3840 x 2160 `--offscreen`
at the owner's settings (`--raster rt --shadows rt`, the bounce with `gi.guide` and `gi.memory`,
`reconstruction.accumulation=on`, `shadow.micromaps=true`), flora motion on,
`renderer.sward.transmission=true`, `renderer.frame.zones=true`, G237's meadow (its cook, the tall
fescue at 1,024 blades a square metre, 6,081 field instances of eight meshes; a near patch is 1 m
square, 214 clusters and about 8,300 triangles at its finest) with `--terrain-far 0`, 18 h on its day,
the coordinator's west view of 2026-12-04 (eye 1.7 m over the trail looking west, towards a low sun)
held still: `--frames 240 --repeat 3 --warmup 60 --wait-quiet 20`, 720 recorded frames a flight, a
power file a flight (`nvidia-smi`, the board's power at 500 ms, the samples of the measured frames
at 90 % utilisation or more; another instrument than the owner's meter on the cable). One GPU lock a
flight, two minutes between flights. **The machine was not quiet**: other rows' builds and device
tests on it, others' CPU 40 to 100 % at the flights' ends, so every figure is an upper bound.

**Three interleaved rounds** (off, `caster_m=12`, `contact_m=0.5` with its 16 steps; each cell the
three flights' medians over their 720 frames, ms):

| Variant | GPU span | resolve | bounce trace (`gi sample`) | bounce fold | primary trace | chain (records, CLAS, BLAS, TLAS) | board W |
|---|---|---|---|---|---|---|---|
| off | 14.52, 14.45, 14.95 | 4.05, 4.01, 4.06 | 0.69, 0.69, 0.89 | 0.35, 0.35, 0.30 | 5.70, 5.70, 5.70 | 2.22, 2.22, 2.23 | 404, 406, 397 |
| (d) 12 m | 17.37, 17.74, 17.82 | 5.95, 5.81, 5.81 | 1.60, 1.82, 1.83 | 0.43, 0.37, 0.37 | 5.69, 5.88, 5.88 | 2.22, 2.22, 2.23 | 417, 406, 405 |
| (c) 0.5 m | 15.46, 15.56, 14.99 | 4.41, 4.42, 4.50 | 0.96, 0.96, 0.69 | 0.29, 0.29, 0.35 | 5.88, 5.88, 5.69 | 2.22, 2.25, 2.22 | 349, 391, 410 |

The primary trace and the bounce's trace each have two modes in every variant (5.70 or 5.88 ms;
0.69 or 0.89–0.96 ms), whichever switch is set: the machine's, not the switches'. Every flight built
75,260 cluster structures a frame, the chain held 978 MB and the device 3,870 MiB in all of them.

- **(d) at 12 m costs 3.0 ms of 14.6** (17.64 against 14.64, the means of three): **the resolve's sun
  rays 1.8 ms** (4.04 → 5.86) and **the bounce 1.0 ms** (0.76 → 1.75, its fold 0.05 more), and nothing
  else: it builds nothing (the structures and bytes the same to the cluster), and the pool's posing,
  the records, the cluster structures and the top-level build do not move (the near blades are built
  every frame for the picture under `--raster rt`, R110, whether they cast or not). So **the cost is
  traversal**: rays leaving a sward pixel towards the sun, or in the bounce's cosine directions,
  through 5–8 mm ribbons at about a thousand a square metre. Section 5's walk read 2.9 ms at a low
  sun with the same split (resolve 1.25, bounce 1.39); this view puts more of it in the resolve.
- **(c) costs 0.4 ms**, all in the resolve (4.04 → 4.44 in each round: 0.36, 0.41, 0.44); the span's
  0.7 includes the two modes above.
- **The board's watts hardly move with (d)** (402 → 409 W, the means of three), so the near blades'
  rays are more time at about the same power, not a fuller card: what a traversal that waits on its
  memory rather than issues would look like, which these figures do not show by themselves.

**Against the radius** (one flight each; the 12 m cell is the rounds' mean; pixels: the share of the
capture's pixels whose largest channel moves by more than 24 of 255 against the off flight's, whose
own repeat moves 0.05 %):

| `caster_m` | GPU span | resolve | bounce trace | pixels changed against off | against 20 m |
|---:|---:|---:|---:|---:|---:|
| 0 | 14.64 | 4.04 | 0.76 | — | 27.8 % |
| 4 | 15.04 | 4.37 | 0.89 | 8.8 % | |
| 8 | 16.77 | 5.55 | 1.41 | 26.0 % | 1.72 % |
| 12 | 17.64 | 5.86 | 1.75 | 27.3 % | 0.45 % |
| 20 | 17.70 | 6.07 | 1.78 | 27.8 % | — |

**The cost and the picture both saturate near 12 m** from a standing eye: past it a blade is under a
pixel at 4K and its shadow lands on blades the eye no longer resolves. 8 m keeps 94 % of 20 m's
changed pixels at 70 % of its cost; 4 m a third of them at an eighth. The radius is already the
owner's to set: **8 m is the table's suggestion** for the walk, one figure each and so not a
measurement of the difference between 8 and 12 m (0.9 ms, one pair). The patches inside the radius
(derived, the sward's 1 m cells): about 50 at 4 m, 200 at 8, 450 at 12 and 1,250 at 20, minus the
trail and the pond.

**Against the march's steps** (`contact_m=0.5`, one flight each but 16):

| `contact_steps` | resolve | its cost | pixels changed against off |
|---:|---:|---:|---:|
| 8 | 4.31 | 0.27 | 3.4 % |
| 16 (the default) | 4.44 | 0.40 | 7.1 % |
| 32 | 4.79 | 0.75 | 12.5 % |

**The march is not converged at 16 steps**: twice the steps finds nearly twice the shadowed pixels
(against off, 16 changes 7.1 % of the pixels and 32 12.5 %; the captures of 8 and 32 steps differ
in 8.0 % of the pixels, and 16 against 32 was not compared), because a step of 3 cm along the sun
with a 3 cm thickness skips the thin blades between samples. Fewer steps is no cut while the march's
answer depends on them that much: the steps and the thickness are a pair to settle on the walk (G270).

**The forest staging** (the first forest window, after R318; the same binary, the staging's models:
R219's standing pose by the lake, the eye 14 m over the ground, the forest's own launch arguments,
`--no-lights`, 240 frames three times after 60 of warm-up, the zones, a power file a flight; the
machine quiet but for the window's own rows). Three interleaved pairs, off against `caster_m=12` with
`contact_m=0.5`, then each alone once:

| Flight | GPU span | resolve | `gi sample` | board W |
|---|---|---|---|---|
| off | 15.60, 15.70, 15.66 | 9.08, 9.10, 9.07 | 0.98, 1.00, 1.00 | 422, 418, 419 |
| both | 15.76, 15.68, 15.73 | 9.12, 9.08, 9.08 | 1.00, 1.00, 1.00 | 418, 415, 418 |
| (d) alone | 15.74 | 9.11 | 1.00 | 416 |
| (c) alone | 15.72 | 9.11 | 1.00 | 420 |

`gi sample` was in one mode in every flight (R318 found two on the walk). **At this pose the switches
cost nothing measurable** (0.08 ms of span across three pairs, under the resolve's own spread, and
the resolve 0.01 ms), and **they change nothing in the picture**: the captures of off and of both
differ by one pixel by more than 8 of 255, as two off flights do. The staging's sward is pre-cooked
and counted by the flight (2,853 field instances, `flora.field_instances`, and the 4,926 structures a frame are the same in
every flight); none of its field-kind instances (the sward, the litter) is within 12 m of an eye 14 m
up, so none became a caster, and the march changed no pixel either. **What the forest
pays on foot is owed**: the grounded walk with either switch, which the window had no room for
after R318's 55 minutes and these six flights.

### The first cut: the near blades cast for the sun only

**Chosen by the table**: of (d)'s 3.0 ms, a third is the bounce's rays meeting the near blades, and
the bounce is the term whose picture least needs them (an indirect ray's occlusion by a blade a few
metres from the eye is a fraction of a fraction of the light, where the sun's sharp shadow is what
the owner asked for). The resolve's sun rays, two thirds, are the shadow itself, and the resolve's
files are not this row's tonight; nothing the records or the pool do costs anything here, so a
caster posed less often or a radius that follows the sun buys nothing that the radius above does
not already buy.

`renderer.sward.caster_sun_only` (off; a shortcut, only with `caster_m`): `tlas_references.slang`
gives every top-level record **bit 2, the bounce's own** (`gfx::k_ray_mask_bounce`), exactly where
it carries the caster bit (a caster's own record, R140, included), takes it from every other record
(an untraced one's 0xfe becomes 0xfa), and gives a field-kind caster inside the radius every bit but
it (0xfb); the bounce's sample pass, told by `gfx::k_gi_step_bounce_mask` in its push flags
(`GiStepPush::flags`, which the sample passes left zero), traces bit 2 alone instead of the caster
bit. So the sun's rays (the resolve's, bit 0) meet the near blades as before, and the bounce's
first ray meets exactly what it met with the radius 0.
What it does not change: where a bounce ray lands, the sun ray it takes there (`shadow_ray_blocked`,
the caster bit) still meets the near blades; the eye shell's rays of the same sample pass
(`gi_shell_sample`, `trace_scene_hit`, the caster bit) still meet them, though only drawn clusters
are near casters and the shell's rays leave the frustum; and under `renderer.gi.mode=sky` the
sample's ray is the shadow rays' query (`shadow_ray_blocked`) and keeps meeting them: the cut is the
bounce mode's, the owner's.

**A defect of the cut, found by the second read and mended (2026-12-05)**: the camera's rays traced
`k_ray_mask_camera`, every bit but bit 0 (0xfe), so bit 2 on **a caster's own record (R140) put it
in the camera's way** under the switch (0x05 & 0xfe = 0x04), which no frame without the switch
allows (gfx.md, "The ray mask": the camera meets no caster's own record). Those structures are
built opaque because no camera ray was to enter them (`clas_records.slang`), so on a frame with no
alpha-tested material `ray_visibility.slang`'s culled query could commit a caster nearer than the
drawn surface (a cone-rejected cluster of an open mesh) and write its id; on a masked frame the loop
and the second look skipped it by its entry, at the cost of the traversal (the meadow's primary
trace did not move with the cut: 5.69 to 5.88 ms on both sides, its two modes). The path tracer's
first ray (`path_trace.slang`) was the same case. **The mend is one constant**: `k_ray_mask_camera`
is 0xfa, every bit but 0 and 2, in `cluster_cull.h` and its one mirror in `shaders/scene.slang`
(every camera ray names the constant; none spelled the mask as a literal). Each record kind against
each ray, with 0xfe's answer in brackets where it differs:

| Record | Default | Camera 0xfa | Lights 0x01 | With the cut | Camera 0xfa | Lights 0x01 | Bounce 0x04 |
|---|---|---|---|---|---|---|---|
| drawn, traced | 0xff | met | met | 0xff | met | met | met |
| drawn, untraced | 0xfe | met | — | 0xfa | met | — | — |
| drawn, a field caster in the radius | 0xff | met | met | 0xfb | met | met | — |
| a caster's own, traced | 0x01 | — | met | 0x05 | — (0xfe: **met**) | met | met |
| a caster's own, untraced; a hole | 0 | — | — | 0 | — | — | — |

At the default no record carries bit 2 without bit 1 or 3 beside it, so 0xfa meets exactly the
records 0xfe met and the default picture cannot move. Held by `tlas references: a caster's own
record is its instance's with the caster bit alone, and under the sun's cut` (`clas_records_tests.cpp`:
the camera meets no caster's own record, the bounce's bit meets every one a light meets) and by the
flags' own case in the renderer (`renderer: the sward's caster flags need the radius and the
switch both`). The flag travels in `TlasReferenceParams`' last word, which was its pad (the block stays 128 bytes), and both are set only when the radius is above 0, so
with the switch off or the radius 0 every record is the bytes it was, and every ray but the camera's
traces the mask it traced.

**What it saves** (the slot's release build of this change copied out, the same meadow, view and
flags as the table above, `caster_m=12` against `caster_m=12` with the cut, three interleaved
pairs; the machine as above, the card's line six asks deep at times):

| Pair | GPU span | resolve | bounce trace (`gi sample`) | board W | pixels changed, > 24 of 255 |
|---|---|---|---|---|---:|
| 1 | 17.74, 16.39 | 5.81, 5.82 | 1.82, 0.80 | 409, 412 | 5.89 % |
| 2 | 17.81, 17.06 | 5.81, 5.81 | 1.83, 1.12 | 403, 397 | 5.83 % |
| 3 | 17.27, 16.94 | 5.84, 5.85 | 1.61, 1.13 | 415, 405 | 5.81 % |

- **The cut saves 0.8 ms of (d)'s 3.0** (17.61 → 16.80, the means of three), all of it in the
  bounce's trace (1.75 → 1.02); the resolve, the chain and the structures do not move (75,260 built
  a frame in every flight; the device 3,870 MiB in five of the six and 4,014 in pair 2's full-casters
  flight, a device-wide reading). **Compared within one mode of the bounce** (each flight's
  bounce trace sits in one of the two modes above, set when the process loads): pair 2 is the one pair whose two flights share a mode (both high,
  0.75 ms of span); over every flight, the high mode's full casters (1.82 to 1.83 in the bounce,
  four flights, 17.74 to 17.82 ms) against the cut's (1.12 to 1.13, three, 16.94 to 17.09) is
  0.75 ms, and the low mode's (1.60 to 1.61, two, 17.27 and 17.37) against the cut's (0.80, one,
  16.39) 0.93, so the saving holds in either mode. With the switch off the change costs nothing: this build's
  `caster_m=12` flight reads 17.74 / 5.81 / 1.82 against batch 84's 17.74 / 5.81 / 1.82, and its
  picture moves 0.27 % of the pixels, the bounce's own noise.
- **What the bounce keeps paying**: its trace with the cut (1.02) is above its trace with no
  casters at all (0.76), because where a bounce ray lands, the sun ray it takes there still meets
  the near blades. The two modes of section 8's table are here too (0.80 against 1.12).
- **The error: 5.8 % of the picture's pixels** move by more than 24 of 255 against the full casters
  (25 % by more than 8), the same in all three pairs; two flights of either variant differ by 0.00
  and 0.37 %. Against no casters at all, the cut still moves 23.0 % of the pixels where the full
  casters move 27.3 %. **Seen in the captures** (opened, pair 1): the sun's blade shadows across the
  trail are the same; the near stand's lower half, the band above the trail's edge and the litter at
  its foot, is brighter and paler with the cut. In this backlit view that band's darkening was the
  bounce's rays meeting the near blades, not the sun's, so the cut gives back some of the "uniformly
  lit mat" the owner disliked, in the stand's base. G250's attenuation is the cheap way back to that
  darkening (no ray); whether the 0.8 ms is worth the band is the owner's eye's.
- **The driver's statistics** (`ENGINE_PIPELINE_STATISTICS=1`, one load of each binary): the bounce's
  sample pipeline (`gi_update_terrain`'s `gi_sample_main`) 96 registers and the top-level records
  pass (`tlas_references_main`) 28, the same before and after. The modules' compiles (`<stem>.cost`
  in the debug tree; the first two read "cache hit", the figures the cache stored with the SPIR-V,
  the third "cache stored", a compile): 708 MB peak and 8.5 s for `gi_update`, 726 MB and 10.7 s for
  `gi_update_terrain`, 281 MB and 0.6 s for `tlas_references`, against batch 84's gate tree (cache
  hits too) 708 MB and 5.0 s, 693 MB and 8.1 s, 281 MB and 0.5 s: `gi_update_terrain`'s peak 33 MB
  higher, inside the 687 to 708 MB older trees read for it, and far under `build.shader_pool`'s
  4,096.

**For the owner's walk.** The meadow's own start is a high overview with no sward drawn (no field
instance near the eye: the switches change nothing there), so the command starts at the coordinator's
west view of 2026-12-04, as batch 84's captures did. From the installed binaries of the batch that
merges this (`<bin>`: the folder they were installed to; `<out>`: any folder of yours), every root
named, as a capture:

    <bin>\engine-view.exe --scene $env:ENGINE_LOCAL_ROOT\sward\g237-meadow\scene.json `
      --ddc $env:ENGINE_LOCAL_ROOT\sward\g237-ddc --materials $env:ENGINE_LOCAL_ROOT\staging\v41\materials-b69 `
      --camera-path <folder of the west view's camera path>\path-west.json `
      --terrain-far 0 --time-of-day 18 --time-rate 0 --width 3840 --height 2160 --raster rt --shadows rt `
      --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true `
      --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true `
      --tunable renderer.flora.motion=true --tunable renderer.sward.transmission=true `
      --offscreen --audio off --frames 150 --capture <out>\cut.png `
      --tunable renderer.sward.caster_m=12 --tunable renderer.sward.caster_sun_only=true   # drop the last for the cut off

For a window, leave out `--offscreen`, `--frames` and `--capture` (the path's two keys are one pose, held
for 5 s). Run offscreen before it was written down (`--offscreen --audio off`, a
60 s copy of that path holding the same pose, the slot's release binaries, both lines; the captures
opened: the pairs above). **Where to stand**:
the path's eye, 1.7 m over the trail at (8, 0) looking west into the low sun; then turn to put the
sun behind you. **What to look for**: with the cut, the blade shadows on the trail and on the blades
below the near tips stay; the foot of the near stand is lighter, most of all looking into the sun
(as this row read it; the merged binaries' captures say the other direction shows more, next).

**After the merge (2026-12-05, batch 85's gated binaries, this meadow and these flags, one capture a
side, 150 frames, the sway on).** Looking west into the sun, the cut moves 5.8 % of the pixels by
more than 24 of 255 (25.8 % by more than 8), the figure above. Looking east from (−8, 1.7, 0) to
(12, 0.3, 0), the sun behind the eye, it moves **15.5 %** (37.5 % by more than 8): the near and
middle stand is brighter and flatter throughout, not at its foot alone. With the sun behind, every
blade in view is lit and its sun shadow falls away from the eye, so what darkened the gaps between
the blades was the bounce's rays meeting the near blades, which is what the cut removes. **The cut
shows most with the sun behind, and the walk takes both directions**: whether 0.8 ms is worth it is
judged facing east at least as much as facing the sun.

**What is left, as rows of the roadmap.** **G269**: the resolve's sun rays through the near blades are
1.8 ms of (d)'s 3.0 and untouched by the cut; the next cut is a coarser caster for them, the near
field instances built a second time at a coarser level of their cluster DAG as caster-only records
(bit 0 alone) while the drawn level stays untraced, measured against this table and walked, which
is the resolve's files' and the records pass's work together. **G270**: the contact march's steps
and thickness settled as a pair (32 steps finds nearly twice 16's shadowed pixels), on the walk.

## 9. A coarser caster for the sun's rays (G269)

**Row** G269, batch 86 (2026-12-05). Section 8 found the near blades' shadows cost 3.0 ms on G237's
meadow at the owner's settings, the resolve's sun rays 1.8 of it and the bounce 1.0, all traversal,
and G268's cut takes only the bounce's part. This row asks whether the lights' rays could meet a
coarser level of the near patches' cluster DAG instead of the drawn blades. **The design and the
count were written before the build**; the measurements are below them.

**The count** (derived, from figures on other pages; the flights' own counts follow). G237's tall
fescue at 1,024 blades a square metre (`dense`) is three rungs a patch: the near rung's 5,120
triangles, the coarse ribbons' 3,072 and the cards' 96 at most ([grass kinds](grass-kinds.md)), 214
clusters in all (section 8's setup). The default patch splits its 66 as 35, 28 and 3, about 37 and 27
triangles a cluster ([grass sward](grass-sward.md#the-mend-k_sward_version-9)), so the dense patch is
about 120, 90 and 4. From a standing eye inside 12 m there are about 450 patches (section 8), every one
drawing its near rung at 4K (the coarse rung takes over at 25 m).

- **What a second level costs.** A caster entry is an entry like a drawn one: a block of the
  deformed-vertex pool posed every frame (the near blades sway), and a cluster structure built every
  frame. The coarse ribbons as casters are about 450 x 90 = 40,000 more structures a frame, 54 % on
  the 75,260 the view builds, which at the chain's 2.22 ms for those is about 1.2 ms if it scales
  linearly, and the pool poses 60 % more of the near rung's triangles again. The cards are about
  450 x 4 = 1,800 structures (2.4 %, about 0.05 ms) and 96 triangles a patch.
- **What it can return.** At most the 2.8 ms the near blades' rays cost. The coarse ribbons keep 60 %
  of the near rung's triangles in three quarters of its clusters, so their traversal would have to be
  cheaper than the blades' by more than their own 1.2 ms of build and the posing: **by the count the
  coarse ribbons do not pay, and the cards are the candidate**, cheap to build, traversed as masked
  quads (the mask loop, or the micromaps where the bake made them) instead of thousands of 5–8 mm
  ribbons. Their error is the price: the cards are the patch's impostor, so the shadow is the cards'
  alpha silhouettes and not the drawn blades' own, and a drawn blade beside a card can take the
  card's shadow, which no ray offset covers at 0.1 m of error.
- **The drawn clusters leave the lights' structures.** If they stayed, a ray would meet both and pay
  more. So inside the radius the drawn record keeps the mask it has with the radius 0 (0xfe, no
  caster bit) and the instance's own caster record (R140) carries the coarser cut with the caster
  bit alone (0x01), met by every light's ray and by the bounce (under G268's cut, by no bounce ray),
  never by the camera. **Every ray that traces the caster bit meets it**, not the lights' alone: the
  bounce's rays and its samples round the eye (stage 4) without G268's cut, the reflections' and
  the refractions' rays (`trace_scene_hit`: a surface's, a pane's, the water's), and the reference
  path tracer's shadow and bounce rays. Under (d) alone they met the drawn blades, so near the eye a
  reflection or a bounce now meets the cards too. Only the camera's rays (0xfa: the ray path's
  primaries and its tie scan, the path tracer's first ray) never meet it; the far field's own
  structure and the micromap probe's test structure hold no such record.

**The design.** One shortcut, `renderer.sward.caster_error_m` (metres, 0 off), beside
`renderer.sward.caster_m`, on the ray path and with the casters in records of their own (R140,
`renderer.rt.caster_instances`, which is off by default: without it the setting does nothing, since
a caster sharing its instance's structure shares the drawn record's mask too; a run that sets the
error without the radius, the ray path or those records is told so in one warning when its settings
are resolved, "renderer.sward.caster_error_m off, the drawn blades cast"):

- **The cut** (`near_field_casts` in `cluster_cull.slang`): on a camera's run, a pair of a field-kind
  instance (one whose caster policy, read from its asset's species, is untraced and casts its rest
  pose: `k_instance_untraced` and `k_instance_shadow_rest` together, whatever made the asset; the
  list of who carries it today is `tlas_references.slang`'s, the same key (d) and G268 use) whose origin is inside the radius (tlas_references.slang's test, on the same operands)
  that the picture does not draw is kept as a caster when its transition is acceptable by the
  picture's test **or** by its world error being at most the setting, on both sides: the cascades'
  texel rule (R103) with a world error for the texel. So the caster cut is the coarser of the
  picture's and the error's, never finer, one cluster on every path, and it switches at once (no
  fade band). The cards' own error is 0.1 m and the coarse ribbons' 12 mm, so 0.1 or more casts the
  cards and 0.012 to 0.1 the ribbons; one setting measures both.
- **A cluster both cuts take is drawn and casts nothing.** Where the picture already draws the cut's
  cluster (a patch drawn at its cards, a one-level mesh) the drawn record has no caster bit, and the
  same pair as a caster entry too would let an instance's drawn and caster entries outnumber its
  clusters, which is the room the records pass gives each instance (`slots`). From a standing eye at
  4K a patch inside 12 m is never drawn at its cards, so the sward loses nothing to it; a mesh whose
  coarser level is under the setting casts nothing inside the radius, which the case below holds.
  The rungs' distances follow the picture's resolution and LOD threshold: at 1080p the coarse
  ribbons take over at about half of 4K's 25 m, so with an error between the ribbons' and the
  cards' a patch near a 12 m radius drawn at its ribbons would cast nothing (the cards' setting
  keeps it casting); the flights below are 4K only.
- **What else follows**: only pairs inside the view's frustum, as (d) (G252 stands); not with
  streamed cluster pages (the streaming branch of the cut is left as it is); the records pass builds
  a field-kind instance's casters on the ray path with own records, and refuses any other untraced
  instance's casters as it always has (R110's case pins that); the top-level pass
  takes `k_field_caster_coarse` beside the sun-only flag in `TlasReferenceParams::field_caster_flags`
  (no new field: the block stays 128 bytes), and the cull the radius and the error in
  `CullParams::raster`'s z and w, which were unused (the block stays 1,856 bytes).

**Held by** `renderer: renderer.sward.caster_error_m casts a coarser cut and not the drawn one`
(`untraced_tests.cpp`): a field-kind cube carrying one authored level above it, the same cube moved
1.5 m at 0.5 m of error, drawn with the radius alone, with the error at 1 m and at 0.1 m. The shadow
on the ground says which cut cast it: the drawn cube's 1,249 pixels with the radius alone, the moved
cube's 871 and none of the drawn's with the error past the level, and no shadow with the error under
it; the picture's ids are the same in all three, and the coarser cut is 6 structures more (58, 64,
58). Run once before the case set `renderer.rt.caster_instances` (so with the coarser cut never
engaged, which is main's behaviour) it failed on all four of its checks. Beside it, in `gfx`,
`tlas references: a near field instance's own record casts its coarser cut, and its drawn one
nothing` holds the masks: with the flag, the field's drawn records are met by no light, its caster
records inside the radius by every light and never by the bounce, and the camera meets no caster
record.

### What the flights found (2026-12-06)

The meadow as G268 flew it (section 8): `--terrain-far 0 --time-of-day 18 --time-rate 0`, 4K,
`--raster rt --shadows rt`, the bounce with its guide and memory, the accumulation, micromaps,
flora motion, `renderer.sward.transmission=true`, `renderer.frame.zones=true`, a 60-second hold at
each eye, `--frames 240 --repeat 3 --warmup 60`, `ENGINE_PIPELINE_STATISTICS=1` on every flight,
the tree's `msvc-release` engine-view (45658f2d0) copied out, one GPU lock a flight and two minutes
between them, a power file a flight. Three settings, interleaved: **A** `caster_m=12` (G268's full
casters, the owner's (d)), **B** A with `renderer.rt.caster_instances=true`, **C** B with
`caster_error_m=0.5` (the cards). The machine was never quiet: other rows' builds and device tests
ran throughout (CPU 12 to 84 % at the starts, 6 to 27 GB free physical; one flight waited nine
minutes for the 14 GB floor), so every figure is an upper bound.

**Looking into the sun** (west, the eye at (8, 1.7, 0)), medians of each flight's 720 frames, ms:

| | span | resolve | gi trace | traced primaries | rt chain | structures | board, W | device, MiB |
|---|---|---|---|---|---|---|---|---|
| A1, A2, A3 | 18.03, 17.70, 17.59 | 6.02, 5.72, 5.74 | 1.83, 1.82, 1.81 | 5.77, 5.77, 5.58 | 2.22 | 75,129 | 409, 411, 414 | 3,879 |
| B1, B2, B3 | 17.13, 17.41, 17.68 | 5.72, 5.72, 5.74 | 1.56, 1.76, 1.77 | 5.51, 5.51, 5.69 | 2.21 | 75,129 | 421, 415, 411 | 3,879 |
| C1, C2, C3 | **15.69, 15.72, 15.44** | **4.48, 4.49, 4.42** | **1.18, 1.18, 1.18** | 5.51, 5.70, 5.70 | 2.21 | 75,543 | 415, 405, 410 | 3,913 |
| ribbons (0.05), once | 17.24 | 5.63 | 1.52 | 5.52 | 2.45 | 85,972 | 422 | 4,050 |

- **The cards pay, and by more than the count allowed.** Every pair, C against A: the span 2.35,
  1.98 and 2.15 ms less, the resolve 1.54, 1.23 and 1.33, the bounce's trace 0.65, 0.64 and 0.63;
  against B, 1.7 ms of span. The near casters cost 3.0 ms in section 8; the cards take two thirds of
  it. They cost 414 structures a frame (0.55 %, against the count's 1,800: only the patches in the
  frustum cast) and the chain's time does not move; 34 MiB of device memory.
- **The coarse ribbons do not pay**, as the count said, though for a smaller cost than it said:
  10,843 structures more (the count's 40,000 took every patch in 12 m), 0.24 ms more chain, 0.1 ms
  less resolve and 0.24 less bounce than B, so about the span B has.
- **Own records pay a little by themselves** (B against A): the traced primaries 0.26 ms and the
  bounce 0.06 less, the camera no longer passing through the casters in its structures.
- **The picture changes, and much**: the pixels whose largest channel moved by more than 8 and 24
  between captures of the same eye at the flight's last frame. Run to run, A moves 0.16 % and
  0.02 % (A1 against A2, A2 against A3), B 1.06 % and 0.32 %, and **C 9.12 % and 2.82 %** (C2 against
  C3: the cards' shadow is less settled between two runs of the same frame, cause not found; the
  frames' caster counts are the same, 648 to 650). A against C: **17.8 to 23.0 % and 6.8 to
  8.6 %**; B against the ribbons 15.5 % and 5.1 %. Seen at full size, the near ground's streaked
  light between the blades' shadows (the sun is low and ahead) becomes a broad darker band with a
  few blotches, the cards' silhouettes; the mid-ground's grass reads a little lighter.

**With the sun behind** (east, the eye at (-8, 1.7, 0)), A and C only, three pairs after the hold:

| | span | resolve | gi trace | traced primaries | rt chain | structures | board, W |
|---|---|---|---|---|---|---|---|
| A1, A2, A3 | 19.75, 20.18, 20.10 | 5.89, 5.92, 5.93 | 1.96, 2.01, 2.00 | 7.46, 7.64, 7.64 | 2.08 | 71,075 | 428, 415, 414 |
| C1, C2, C3 | **17.43, 17.22, 17.09** | **4.43, 4.48, 4.43** | **1.15, 0.85, 0.85** | 7.59, 7.70, 7.70 | 2.10 | 71,538 | 412, 417, 420 |

- **The saving holds and is larger**: 2.31, 2.97 and 3.01 ms of span a pair, the resolve 1.46 to
  1.49, the bounce 0.8 to 1.2, for 463 structures and 0.02 ms of chain; the board's watts unmoved.
- **The picture**: A against C, 25.0 to 31.6 % of the pixels over 8 and 8.9 to 13.2 % over 24. Run
  to run, this time A is the unsettled one (A1 against A2 13.9 % and 5.4 %) and C the settled one
  (0.05 %): which side's last frame varies between runs depends on the direction, so a count
  against one capture is that much uncertain. **It is not the sway**: the world clock is stepped by
  the frame, so every capture is the same pose (`world_time_s` 3.983 s at the captured frame 239 in
  every flight's record, each flight `deterministic`); what moves it was not found (the second
  read, 2026-12-06: C1's bounce traced at another level from C2's and C3's, 1.15 against 0.85 ms,
  as R323's two-moded sample, yet the west's C2 and C3 differ by 9 % at the same 1.18). So every A
  against C count, both directions, is an upper bound on what the cut changes, by up to the
  run-to-run figure of its direction, and the bounce's saving from the east is 0.8 or 1.1 ms by the
  level its process took. To the eye at the near blades (the owner's own
  commands' captures, below): the lit tips stand much as they did, and the blades under them lose
  the fine shade each blade throws on the next, which comes back as a few broad, softer dark patches.

**Off draws main's bytes.** Main (027a6190, copied out) flown once at A from the west beside the
tip's three: span 17.66 ms and resolve 5.76 (the tip's A 17.59 to 18.03, 5.72 to 6.02), the same
75,129 structures, and its capture against the tip's A1 0.01 % of the pixels over 8, under the
tip's own run-to-run 0.16 %. The driver's statistics of the pipelines the change touches (every
other pipeline of `cluster_cull`, `clas_records` and `tlas_references` identical): `cull_main` 72
registers either side, its binary 72,960 to 73,472 bytes, 16 bytes of local memory either side;
`cull_items_main` 77 to 76 registers, 72,064 to 72,320 bytes; `records_main` 30 registers,
4,096 to 4,224 bytes; `tlas_references_main` 28 registers, 4,480 to 4,864 bytes. The shader
compiles (the `.cost` beside each SPIR-V, peak and seconds, before and after): `cluster_cull` 333 MB and 5.5 s, then 333 and 4.8; `tlas_references` 281 and 0.6, then 281 and 0.7; `clas_records` 324 and 1.4, then 296 and 7.7; `clas_records_trail` 297 and 1.6, then 297 and 7.5.

**What it means.** The coarser caster pays: about 2 ms of the 3.0 the near casters cost from the
west and 2.3 to 3.0 from the east, more than the count's ceiling because the bounce, too, stops
tracing the drawn blades. What it costs is the look of the sun's shadows close to the eye: the
cards are the patch's impostor, so the shadow is theirs and not the blades'. Whether that trade is
the right one is the owner's to judge on a walk; it stays off. The step between the two, a level
built for the sun's rays (fewer, wider ribbons than the coarse rung, about the cards' cost), is
G274.

**For the owner's eye** (run offscreen first, every root named, at the tree's `msvc-release`
binaries; `<bin>` is the folder holding engine-view, `<L>` the local folder). Facing the sun:

```
<bin>\engine-view.exe --scene <L>\sward\g237-meadow\scene.json --ddc <L>\sward\g237-ddc
  --materials <L>\staging\v41\materials-b69 --camera-path <folder of the two views' camera paths>\path-west.json
  --terrain-far 0 --time-of-day 18 --time-rate 0 --width 3840 --height 2160 --raster rt --shadows rt
  --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true
  --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true
  --tunable renderer.flora.motion=true --tunable renderer.sward.transmission=true
  --tunable renderer.sward.caster_m=12
  --tunable renderer.rt.caster_instances=true --tunable renderer.sward.caster_error_m=0.5   # drop this line for off
```

With the sun behind, `path-east.json` in place of `path-west.json`. Look at the bare ground in the
near right corner facing the sun (the streaks of light between the blades' shadows) and, with the
sun behind, at the blades just below the lit tips in the lower third of the picture.

## 10. A caster for the canopy past the radius, on paper (G251)

**Row** G251 (2026-12-16). Its line: a shell at the sward's top carrying the gap fraction as
coverage, swayed by the blades' wind phase, a caster only, for past the radius (section 8: the near
casters' cost and picture both saturate near 12 m from a standing eye). **Worked by hand before any
code, and nothing was built**: the arithmetic below says the shell as written neither saves rays nor
keeps the look, and one set of flights with the switches that already exist decides whether the
narrow form that survives is ever worth building. Every figure is **derived** (arithmetic on the
figures of sections 1, 8 and 9, [grass kinds](grass-kinds.md#6-a-sward-that-covers-its-ground-g255)
and [renderer](../subsystems/renderer.md)) unless marked otherwise; no flight was made for it.

**The frame it would work in.** G237's view (section 8): the eye 1.7 m over the trail, pitched 4°
down (the path's target 20 m ahead at 0.3 m), the camera's 55° vertical field (`camera_path.h`'s
`fov_y`) over 2,160 rows, so 0.444 mrad a row and **5.3 mm a pixel at 12 m**: a 5–8 mm blade is one
to one and a half pixels there, which is section 8's "a blade is under a pixel at 4K". The canopy's
top, about 0.5 m, is 1.2 m under the eye; past a radius R it fills the rows from the horizon down to
`atan(1.2 / R)`:

| R | rows past it | share of the frame, at most |
|---:|---:|---:|
| 8 m | 335 | 15.5 % |
| 12 m | 224 | 10.4 % |
| 20 m | 135 | 6.2 % |
| 64 m (the cards' end) | 42 | 2.0 % |

So **everything past 12 m is at most a tenth of the standing picture**, at full width; on G237's
view the 12 m line is row 1,142 and the horizon row 935. The trail in it (1.5 m wide, 12 to 64 m)
subtends `1.7 · 1.5 / 2 · (1/12² − 1/64²)` = 0.0085 sr, **about 43,000 pixels, 0.52 %** of the
frame, of which only the part in a stand's shadow could change.

### What a light's ray meets past the radius, today and with a shell

Today (sections 3 and 4) a field instance's drawn records carry 0xfe past the radius: no light's ray
(0x01) meets them, and the untraced field has no other record. So a sun ray from any receiver past
the radius passes through the sward and meets only what is traced (trees, rocks, buildings).

| The ray leaves from | Today, past the radius | With a shell at the top |
|---|---|---|
| **the ground** under a stand | the trees; the stand never | the shell over it, with the whole stand's gap |
| **a near blade** inside the radius, its ray running out past the ring | the drawn blades up to the ring, nothing past it: within `h / tan β` of the ring (2.84 m at 10°, 0.87 m at 30°, 0.29 m at 60°, for a 0.5 m stand) the blade loses the casters on its sunward side | the shell past the ring, closing that band |
| **a blade or a card** past the radius | the trees (G250's law, when on, darkens it with no ray) | the shell above it, which is above every point of it |
| **a tree's trunk**, a rock or a body standing in the grass past the radius | the trees; the grass round its foot never | the shell over the stand round it, down to the ground |

**On the field's own pixels the shell fails.** Every drawn point of a stand is under a shell at its
top, so a ray from any of them crosses the whole canopy's coverage: the sun share `exp(−k_s L)` at
any height. The picture past 12 m is the canopy's top, though, and from a grazing eye what is seen
of a canopy lies near its top. With the view's gaps and the sun's taken as independent (section 1's
law along both rays, no hot spot; that step is this page's, no source read for it), the share of the
seen canopy in the sun is `k_v / (k_v + k_s)` for a deep canopy, which is what the drawn blades give
as casters and what G250's law gives point by point. On G237's tall fescue (the drawn leaf area
3.53, grass kinds' table), χ = 0.5:

| Sun | seen canopy lit, at 12 m (view 5.7°) | at 30 m (view 2.3°) | under a shell at the top |
|---:|---:|---:|---:|
| 10° | 0.64 | 0.82 | 0.00001 |
| 30° | 0.85 | 0.93 | 0.024 |
| 60° | 0.93 | 0.97 | 0.21 |

A shell met by the field's own rays darkens the far meadow's direct sun to between nothing and a
fifth of what it should be: **a dark ring at the radius**, the shards the renderer measured when a
coarser surface stood above its own receivers ([renderer](../subsystems/renderer.md#static-structures-for-rigid-forms),
"No LOD bias for the rays"). The repair is a coverage that takes only the leaf area the ray crosses
(`L · min(1, Δy / h)`, Δy the rise from the ray's origin to the shell): that is G250's law point by
point, given back as one hit-or-miss answer a ray instead of a number, at the cost of a non-opaque
candidate in every such ray. **The field's own pixels are G250's, never a shell's.**

**The ground under a stand cannot be seen past 12 m on G237's meadow**: the view's own gap through
3.53 of leaf area at 5.7° is 10⁻⁹ by the law (2 × 10⁻⁷ with the drawn blades' measured G of 0.43,
below), and at 2.3° nothing. On a sparse forest sward (red fescue's 0.19) it is seen, and the bake
already shades its floor for all its light (`exp(−0.5 · canopy LAI)` in the floor's albedo,
[flora](../subsystems/flora.md), "Near and far"); the part that follows the sun is G250's far ground,
by the law and with no ray.

**What only a caster can shade** is a receiver that is not the field: the bare trail beside a stand,
a trunk's foot, a rock, a body. For those the shell's mean must equal the blades' it stands for, or
the ring is there again. The share of the sun reaching such a receiver through a stand of the drawn
leaf area L, by the blades (G at the cook's measured cover from straight above, held at other
elevations: `G = −ln(1 − cover) / L`, 0.43 for tall fescue, 0.45 cocksfoot, 0.51 red fescue) and by
the law at χ = 0.5 (the line's "gap fraction"):

| Sun | tall fescue (L 3.53): blades / law | cocksfoot (2.40) | red fescue (0.19) |
|---:|---:|---:|---:|
| 10° | 0.0002 / 0.0000 | 0.002 / 0.0003 | 0.574 / 0.532 |
| 30° | 0.048 / 0.024 | 0.116 / 0.080 | 0.824 / 0.819 |
| 60° | 0.173 / 0.207 | 0.289 / 0.343 | 0.895 / 0.919 |

The law against the blades is up to 0.054 of the sun apart (cocksfoot at 60°), half the light in a
dense stand's shadow at 30°: small on a lit trail, but a step. **A stand-in carries the drawn blades'
own gap, measured by the cook at the sun's elevations** (as `blade_cover_from_above` measures it from
straight above today), and then the mean is the same on both sides of the ring by construction. The
blades' G at other elevations is not measured anywhere: that the drawn blades act nearly spherical
from above (0.43 to 0.51, against the erect law's 0.29) is all that is known.

**The texture at the ring.** Inside it, the blades' sharp shadows (section 1: a sward's shadow on its
own ground is sharp); outside, the shell's pattern. At 12 m both are at the pixel (5.3 mm), so a
pattern of cells at a blade's width, each with a fixed threshold in [0, 1) that the ray's coverage is
compared with, is the same grain in world space and moves with the sway. **A fade that costs no
second ray**: in a band past R, a patch's own hash against its distance chooses blades or shell, the
one function on both sides, so the ring becomes a dither of 1 m patches. Neither is built.

### What it would save

**Rays: nothing, on either scene.** Past the radius no light's ray meets the sward today, so a
stand-in takes no traversal away; it adds a non-opaque candidate to every sun ray that crosses it,
and a candidate the forced-opaque shadow query cannot take (the shell must go through the
alpha-tested loop, or it shadows as a sheet).

- **G237's meadow**: what the blades themselves cost past 12 m is section 8's radius table, one
  flight each: 12 m to 20 m added 0.21 ms of resolve and 0.06 ms of span and changed **0.45 %** of the
  pixels by more than 24 of 255. That is **the ceiling of what any stand-in for them could save out
  to 20 m**, and of what it could show; past 20 m nothing was flown.
- **The forest at 4K** (section 8's staging, the eye 14 m up): no field instance is within 12 m of
  the eye, every field pixel is past the radius, and (d) at 12 m with (c) cost 0.01 ms of resolve and
  0.08 ms of span, inside the spread, and changed one pixel. **No ray is saved there, at any
  radius**: today's sun ray from a field pixel there already meets only the trees.

**The structure's bytes: added, never saved.** Two forms:

| Form | Forest staging (2,853 field instances; 4,926 structures a frame) | G237's meadow (6,081; 75,260 a frame) |
|---|---|---|
| one caster cluster a patch, posed and built a frame (as section 9's cards) | at most 2,853 more structures (+58 %), at the per-frame set's 8,832 bytes reserved each: **25.2 MB** | the patches past 12 m in view, at most 5,631 (+7.5 %): **49.7 MB**, about 0.17 ms of chain at its 29.5 ns a structure |
| one static shell over the field, two triangles a square metre, built once and packed | at most 5,706 triangles, about 45 clusters: **about 0.07 MB** at the packed forms' 1.6 KB a cluster, one top-level record a frame | at most 12,162 triangles, about 95 clusters: **about 0.15 MB** |

(The reservation is the driver's most a cluster, [renderer](../subsystems/renderer.md), "At the size
they are"; the packed mean is 382 MiB over 250,832 clusters there; the chain's 2.22 ms over 75,260
structures is section 8's.) The static form costs nearly nothing to keep, casts outside the frustum
too (G252's fault does not arise for it), and sways only through its coverage's cells; the per-patch
form is G269's machinery and costs about 0.17 ms of chain on the meadow before it shades anything.

### What a ray meets, with G250, G269 and G274 beside it

| Receiver | Inside the radius | Past the radius |
|---|---|---|
| a field pixel (blade or card) | the drawn blades with (d); with `caster_error_m` and the casters' own records, G269's cards or G274's caster rung instead; G250's law is refused while either caster is on (section 12) | G250's law alone; no ray meets any grass |
| the ground under a stand | the same casters (unseen on a dense stand) | the bake; G250's far ground when it lands |
| bare ground beside a stand, a trunk's foot, a rock, a body | the same casters | **nothing**: the one place a stand-in would be the only answer |

**Inside the radius G250 and the casters count the drawn leaf area twice.** G250's law takes the
whole canopy's leaf area, and with (d), G269 or G274 on, a field pixel's ray also meets the drawn
leaves: on G237's tall fescue that is 3.53 of the canopy's 4.0 (grass kinds, section 6), not a few
hundredths, so the two are not to be on together there until the law takes `canopy − drawn` where a
caster stands.

### The finding, and the flights that decide the rest

- **The shell as the line writes it is not built.** Met by the field's own rays it darkens the far
  canopy to a fifth or less of its sun (the table above); made to take only the leaf area a ray
  crosses, it is G250's law with noise and a candidate a ray. It saves no ray on either scene, and
  costs 0.07 to 50 MB by its form.
- **What survives is narrow**: a caster that only non-field receivers' sun rays meet past the radius,
  carrying the drawn blades' own gap by elevation. On G237's standing view it can change the
  trail past 12 m (**0.52 % of the frame**) and whatever else stands bare in the grass there, and
  the blades themselves changed 0.45 % between 12 and 20 m. If it is ever built: the static
  form; a shadow-only mask bit (bit 4: every drawn record
  without it under the switch, the shell's record 0x10 alone, the sun's query of a non-field receiver
  0x11 through the alpha-tested loop, the camera's mask 0xea, which at the default meets exactly what
  0xfa meets); the dithered ring above; off, every record's bytes as today.
- **The vertex tier's part of the line** (the nearest cascade's sward posed rather than at rest) needs
  no shell: it is the deformed-vertex pool posing the cascade's field entries, which is G252's
  mechanism.
- **The flights that decide** (not yet flown): G237's meadow from both of section 9's eyes,
  `caster_m` at 12 twice, 20 and 64 (every drawn patch to the cards' end; the cards cast past
  about 21 m, section 7), each capture against the first 12 m one, counted over the rows past the
  12 m line and the whole frame at more than 8 and 24 of 255. **The rule**: if 64 m against 12 m
  changes, in either direction, more than 1 % of the frame's pixels by more than 8 of 255 in the
  rows past the 12 m line, and more than twice what the second 12 m flight changes there, the narrow
  form is built behind its switch and judged against that table; otherwise G251 closes with this
  section as its reason.

## 11. A rung for the sun's rays (G274)

**Row** G274 (2026-12-16). Section 9 left two ends: the cards as the near casters save about 2 ms
from the west and 2.3 to 3.0 from the east and lose the blades' fine shadows; the coarse ribbons
keep them and save nothing. This row cooks a rung between, for the casters only. **Written before
any build or flight**: the arithmetic and the design are below. First built on 2026-12-18 at main's
8 mm leaf floor (G302), when the cook's first error was measured (below); the counts, the flights and
the pictures are owed to the handed run, and nothing here is promised before them.

**The errors the rung must stand between.** In the code at the base (`sward.cpp`, `solve_sward`)
the coarse ribbons' error is twice the profile's widest leaf and the cards' half its longest: for
tall fescue (leaves 0.05 to 0.70 m, 3 to 13 mm wide) **26 mm and 0.35 m**. Section 9's 12 mm and
0.1 m are perennial ryegrass's (leaves to 0.20 m, 6 mm wide): its meadow was flown with ryegrass
swards, while `content/test-scenes/meadow/dense.flora.json`, which this row's flights cook, is tall
fescue. Every comparison with the cards here is made on tall fescue, against 0.35 m; the cook's
provenance (`caster_rung_cards_error_m`) states it.

**What a rung must save.** From section 9's west table, against B (own records, the drawn blades
casting): the cards save 1.7 ms of span; the coarse ribbons, the same leaves at two segments instead
of three, take 0.28 ms off the resolve and the bounce and add 0.24 ms of chain. So **the rays' cost
goes with the number of separate leaves they pass, not with their triangles**. As a model, resting
on that one pair and so an estimate: the trace above the cards' is 1.51 ms at the near rung's leaf
count and scales with it, the chain 0.24 ms and scales with the triangles, and a rung keeping one
leaf in k at two segments saves about 1.70 − 1.75 / k ms against B: **0.83 at k = 2, 1.12 at 3, 1.26
at 4**. A pruned stand keeps exactly one in k, whatever the shoot's leaf count. Those figures are
section 9's, on the ryegrass meadow; on tall fescue's longer leaves neither the trace nor the saving
carries over, so the flights measure B, C and D afresh on one scene.

**Three forms, worked on the solver's own leaves.** Consecutive leaves of a shoot stand in opposite
ranks (`angle = shoot_angle + (leaf % 2) π`) and draw their own lengths, so a ribbon over a shoot's
run is about 0.67 of a leaf from the leaf it replaces (0.47 m for two 0.7 m leaves): the first
draft's rule could build no rung on either recipe. The error a sun ray sees is how far the shadow's
caster moves: for a leaf the rung drops, the most its fine axis lies from the kept leaf's at one row.
The table models the solver's leaves (its lean, droop, heading and length draws, the four ranks of
`leaves_per_tiller` 4, roots uniform over a 1 m patch, three rows of the axis; the cook measures over
all 25 rows and every leaf, its clumped roots included), the largest over the four ranks, metres:

| recipe | kept | (b) one in n at random: mean / max | chosen farthest first: max |
|---|---|---|---|
| G237 (1,024 a m², growth 0.45 to 1) | n = 2 | 0.15 to 0.18 / 0.29 to 0.36 | 0.19 |
| | n = 3 | 0.16 to 0.21 / 0.30 to 0.50 | **0.24** |
| | n = 4 | 0.18 to 0.21 / 0.38 to 0.50 | 0.28 |
| default (256 a m², growth 0 to 1) | n = 2 | 0.22 to 0.26 / 0.33 to 0.63 | 0.30 |
| | n = 3 | 0.23 to 0.27 / 0.47 to 0.58 | 0.37 (over the cards) |
| | n = 4 | 0.25 to 0.31 / 0.49 to 0.72 | 0.41 (over the cards) |

- **(a) Leaves grouped by rank and by length across the shoots of a patch.** The grouping wanted is
  the one whose members lie nearest their stand-in by that distance; ranks and lengths are inputs
  to it, not the measure. Chosen farthest first (each new kept leaf the one farthest from every kept
  so far, the first drawn leaf first), every leaf of every shoot a candidate, it states the last
  column: the best maximum a choice of that many can claim, to within the method's factor of two.
- **(b) A pruned stand**: one leaf in n kept as it stands, widened to carry the leaf area of those
  it stands for. Cook, Halstead, Planck and Ryu (2007, ACM Transactions on Graphics 26(3), 79) render
  a random subset of an aggregate's elements and alter them statistically so the whole looks the
  same, the amount set by screen size; **their abstract was read, the paper's body was not** (the
  publisher's library copy redirects to a page without it), so the area rule here is this page's own
  reading of that aim, and their contrast correction is not used (a shadow ray's answer is a hit or
  none; the area is what holds the cover). Chosen at random, the distance to the nearest kept like
  leaf has a long tail: the maximum is half again the chosen one's. To promise 0.1 m on G237 every
  leaf would have to be kept: at n = 2 the mean alone is 0.15 m.
- **(c) The error defined as the coarse ribbons' is**, twice the ribbon's width: about 50 mm for a
  ribbon three leaves wide. The coarse rung may state it because its leaves stay where they were (two
  segments for three); a rung that moves a leaf's shadow 0.2 m would state a quarter of it. It
  promises the cover and nothing of where the shadow falls, and the caster cut, which trades the
  rung for the ribbons by that number, would take it at settings where it is wrong.

**The form taken: the pruned stand, its kept leaves chosen farthest first, one in three** (`caster_leaves` 3). Its error is honest (the measured distance, the largest over the patch, plus half the
width the ribbon adds), it stands under the cards on G237's recipe, and it keeps 342 of 1,024
leaves, 1,026 triangles a patch against the near rung's 5,120 and the coarse rung's 3,072. **Its
error was a range until the cook measured it** (0.229 m, below): 0.24 m by the table's three-row model; 0.18 to 0.36 m
by a second worked estimate (342 kept leaves covering a space of roots and tips of about 0.3 m⁵, a
covering radius near 0.18 m, farthest first's maximum one to two times that). The thinner patches
the meadow's cook also makes stand farther, about 0.25, 0.28 and 0.32 m at three quarters, a half
and a quarter of the density; one that builds no rung casts the coarse ribbons at D's setting, and
the stage says which. **Measured on the first build** (2026-12-18, the 8 mm floor): on G237's recipe
at full density the cook measured **0.229 m** against the cards' 0.35 (the case's own line; the
coarse ribbons' 26 mm), inside the worked range and under the table's 0.24. The default recipe
(perennial ryegrass, cards at 0.10 m) builds **no rung** at either n: at n = 2 it keeps 64 leaves and
measures 0.110 m, at 3 it keeps 43 and measures 0.168 m, both over its cards, so the table's
default rows, worked at the old 2.5 mm floor and against tall fescue's cards, do not hold. The thinner
patches' errors were not measured that night.
**What it keeps is the texture of the blades' shadows, not their places**: streaks of a leaf's shape
at a third of the density, three times as wide, each within about a quarter of a metre of a leaf the
picture draws, against the cards' 25 cm groups at 0.35 m. Whether that is the shadow section 9 missed
is the owner's walk; that its error is two thirds of the cards' is the arithmetic's answer.

**What the light on the ground does.** The kept leaves carry their stand-ins' area, so the leaf area
projected towards the sun is the drawn leaves' at every sun height, and so, to first order, is the
mean light reaching the ground (the gap fraction of a random stand; the reader of this row worked it
with Monsi and Saeki's law, not opened, read as Bailey and Fu 2022 restate it, *Agric. For. Meteorol.*
322:109009, eq. 14). The second order is the term
A² / 2N in the gap fraction's log, A the projected leaf area of the patch and N its separate
leaves: fewer, wider leaves leave the ground darker by about that share, which with this recipe's
leaf area (3.5) is under 1 % with the sun overhead and above 45°, about 2 % at 30° and about 7 % at
15°, the evening sun of the flights. Three things move besides: the sunflecks are a third as many
and about three times as wide; farthest first spreads the kept leaves more evenly than the clumped
stand, so the gaps close a little and the ground darkens a little more; and a short kept leaf
widened to carry a long dropped one's area brings that area down the canopy, so **the shade moves
from the upper leaves to the lower ones**, on the blades below the tips that section 9 asked to keep.
At a low sun a tip height h apart moves a ground shadow h cot β (0.75 m for 0.2 m at 15°); the
cards' 0.35 m has the same property, so the ladder compares like with like.

**The design.** The recipe's `caster_leaves` (`engine.flora.Sward` version 9, 2 to 8 and not with
`sliver`, left out of the key at 0, so every recipe that does not name it cooks the container it
did) cooks the rung after the chain is fitted; the cook's provenance records whether it was built,
its leaves, triangles and error, and what it measured either way. The container build makes it a
part of its own at one level and marks its clusters with a negative parent error (geometry.md, "A
rung the picture never draws"), so no picture, cascade or streamed cut draws them, and
`validate_cluster_lod` accepts them. The renderer measures each mesh's rung error at the upload into
a float a mesh (`caster_rung_meshes`), uploads it only where a mesh has one, and a camera run with
G269's coarser cut takes it in `gfx::CullParams::caster_rungs` and `caster_rung_count`, a row of
their own at the block's end (1,888 to 1,904 bytes: R188 has the pad words behind `field_cut`),
zero in a frame without the cut. In the cull (`caster_rung_error`): for a near field pair, a rung cluster casts where
`renderer.sward.caster_error_m` lies in [its error, the cards'), and a chain cluster whose own error
is under the rung's casts nothing once the setting reaches the rung's, so the ladder is the coarse
ribbons from 26 mm, **the rung from its error**, the cards from 0.35 m. With no table the rung casts
nothing and the chain casts as in section 9. **Off is today**: no committed recipe names
`caster_leaves`, and with it named the picture is the same bytes (the rung is never drawn) and the
caster cut the same until `caster_error_m` reaches the rung's error.

**What it costs a scene that cooks it**: the rung's clusters are pairs like any other, so the cull
dispatch covers them every frame whether the coarser cut is on or not (about a third of the near
rung's clusters a patch at n = 3, the count the flight's statistics give), and their vertices and
clusters are resident. A scene that does not name it pays nothing.

**Held by** `geometry: a caster rung's clusters are drawn by no cut` and `geometry:
validate_cluster_lod accepts a caster rung and refuses a broken one` (`authored_levels_tests.cpp`),
`sward: a caster rung is cooked only where the recipe asks, between ribbons and cards` (on G237's
recipe) and `sward: a caster rung over partly dropped leaves reads the drawn leaves, widened once`
(`sward_tests.cpp`) and `renderer: the caster rungs' table and the cull block's
words` (`flora_motion_tests.cpp`). A device case casting the rung on a field cube is not yet written;
section 9's cube case is its model.

**Owed to the flights** (G237's meadow cooked again from `content/test-scenes/meadow/dense.flora.json`
with `caster_leaves` 3, into a root of its own; west and east; B, C at 0.5 and D at an error between
the rung's and the cards', three interleaved rounds each way, none flown unless the cook built the
rung): the span, the resolve, the bounce's trace, the chain, the structures a frame and the board's
watts; the pixels changed against B and against C by more than 8 and 24 of 255, beside each side's
run-to-run figure; the cook's rung error and leaves; and the owner's walk of D beside C.

## 12. The canopy's own attenuation (G250)

**Written on 2026-12-16 without a compiler; built on MSVC on 2026-12-18 (batch 99) at its first build, its four mirror cases and its two device cases green; its fail-once and the pair are owed.** Candidate (a) of section 3,
behind `renderer.sward.canopy_lai` (the canopy's leaf area index; 0, the default, is off).

**What it does.** A field-kind pixel (the caster policy's `{false, 1, true}`: the sward, the
meadow, the wetland and alpine field species) whose mesh carries a motion contract takes the sun
times the gap law of section 1, `exp(−k(β, χ) Ω L_above)`, in the resolve (`sward_canopy` in
`visibility_resolve.slang`, the law itself in `domain/gfx/shaders/canopy.slang`), in the shaded and
the shadow views alike, multiplied into the sun's visibility beside the contact shadow:

- **L_above** is the canopy's leaf area (the tunable, Ω folded in) times the patch's density share
  where the point stands (`handoff_density_at`: G272's thinning and G278's painted edge, so a
  thinned patch stands for a thinner canopy), times `1 − h`, h the point's arc fraction along its
  blade: the motion contract's record (section 36, 0 at the root, 1 at the tip), which the scene
  already uploads for the flora stage. Leaf area spread evenly over the height is section 1's
  stand-in; the arc fraction stands for the height, exact for a straight blade, and a drooping
  blade's tip reads less leaf area above it than its height would.
- **k** is Campbell's ellipsoidal coefficient with χ = 0.5 (erect grass: wheat at flag-leaf
  ligulation, section 1), Ω = 1 (random placement: a sward is not sown in rows), at the sun's
  elevation over the patch's own plane (its mesh's +y through the instance). Section 1's constants
  and table were read on 2026-11-29. **Campbell's constants (1.774, 1.182, −0.733) are quoted from
  the paper that cites them**, Albasha 2020 (eq. 12): the original, Campbell 1986, "Extinction
  coefficients for radiation in plant canopies calculated using an ellipsoidal inclination angle
  distribution", *Agric. For. Meteorol.* 36:317–321, was looked for again on 2026-12-16 and not
  opened (a search found its citation and a radiative-transfer toolkit's page naming it without the
  formula; the SunScan manual's different-looking approximation, 1.702 / 1.12 / −0.708, stands
  unread). At χ = 1 they give D = 2.0013, so k = 0.4997 / sin β, not exactly section 1's 0.5.
- **The cards** take the same law through their own records (the sward's bake groups are motion
  parts), so a card's lower half darkens as the blades it stands for do. A card mesh with no
  contract asks nothing.
- **What asks nothing**: the switch at 0; a scene with no motion stream; a triangle whose three
  records are all zero (a rigid field species: litter; and the one root triangle of a patch's first
  blade, whose records are zero too). Each returns exactly 1, so the sun keeps its bytes.

**With G245's occlusion byte.** The sward vertex's `ao` byte (section 41, `89 + 166 · arc`, baked
at the cook) is the same depth darkening for light from every side. The two compose by kind: **the
law takes the sun alone, the ao byte the sky's and the bounce's light alone**; G245 must not
multiply the sun, or the base's sun is taken twice. The resolve reads the byte so since G245
(written 2026-12-22, `renderer.sward.vertex_shade`, off; [grass kinds](grass-kinds.md), section 10,
which sets the byte beside this law's own canopy). With that switch off the base's sky light stays
unattenuated, so at a low sun a base reads as lit by the sky and not the sun.

**Beside the near casters: refused.** The law takes the whole canopy's leaf area, the drawn blades'
included, where the cook's ground takes only the undrawn (`canopy − drawn`, `sward.cpp`). How much
a kind draws (grass kinds, section 6, the measured drawn leaf area against its form's canopy):
red fescue 0.19 of 4.0, mat-grass 0.14 of 4.0, wavy hair-grass 0.07 of 2.0, bent 0.24 of 2.0 —
3.5 to 12 % of their canopies — and cocksfoot 2.40 of 4.0 and G237's tall fescue 3.53 of 4.0 (and
G255's slivers' 1.81 of 4.0, the same section). Under the rays with neither caster on the drawn blades cast no shadow on the grass, and the law is
the only answer. **Not refused, and open for a mesh that states no leaf area: the cascaded maps.**
The caster policy's `{false, 1, true}` casts a field kind's rest pose into the nearest cascade, so
under `--shadows csm` (and `auto` without ray queries) the drawn blades already shade the grass
within that cascade's reach, and the law counts them twice there as it would beside (d). The refusal
does not cover it, because on that tier it would turn the law off everywhere; the mend below covers
it the same way (the cascade's reach in place of the radius). **Wherever the drawn blades cast on the grass** —
(d)'s near casters (`renderer.sward.caster_m`, with G269's coarser cut under it), (c)'s contact
march (`renderer.sward.contact_m`), and G274's rung — the law would take the drawn
share a second time: on tall fescue at 53° (k = 0.528) the blades leave a base
`exp(−0.528 · 3.53)` = 0.155 of the sun, the whole canopy's law alone gives 0.121, and the two
together 0.019. **So the switch is refused there**: `sward_canopy_lai()` reads 0 whenever either
caster tunable is above 0, the renderer says so once at its making ("canopy attenuation refused
beside the near casters", with both values), and the frame's words are zeros, which the term
answers 1 to (until G304 the pipeline was made without the term too; the early compile cannot know
whether a mesh states its leaf area, so with the casters it now carries it). The case
"renderer.sward.canopy_lai is refused beside the near casters" holds it (red on the draft before
this, where the law ran regardless). Refused, a dense kind's base under (d) keeps the drawn blades'
0.155 against the whole canopy's 0.121, within a factor of 1.3; a thin kind's keeps nearly the full sun, as without the law.

**What the mend took** (G304; written on 2026-12-22 without a compiler, nothing of it built or run).
Where the sun's query meets the drawn blades the law takes only `canopy − drawn`, and the whole
canopy everywhere else. The two multiply out: `exp(−k · drawn) · exp(−k · (canopy − drawn))` is the
whole canopy's `exp(−k · canopy)`, so on tall fescue at 53° the blades' own 0.155 and the law's
0.780 come to 0.121, on average over the base, on both sides of the radius.

- **The two numbers are the mesh's** ([geometry](../subsystems/geometry.md#leaf-area)): the
  container's section 59 states the drawn and the canopy's leaf area; the sward's cook writes it
  where its recipe asks (`leaf_area_record`, off, [flora](../subsystems/flora.md)), and any other
  stand of leaves may state its own, and takes the law by it where it passes the law's two older
  tests: the field kind's caster policy, by its species, and a motion contract. The renderer makes a
  `gfx::CanopyArea` a mesh of them at the load (`canopy_area_meshes`: both over Campbell's
  denominator; a mesh drawing more than its canopy is a canopy of what it draws, as the ground's
  bake takes it, with nothing undrawn), uploads it
  only where a mesh states one and `renderer.sward.canopy_lai` is above 0, and the resolve reads it
  by the instance's mesh (`ResolveParams::canopy_areas`, `canopy_leaf_area` in
  `visibility_resolve.slang`). **For such a mesh the tunable is only the switch**: its canopy is its
  own, so a meadow of several kinds takes several canopies. A mesh that states none takes the
  scene's one number, and is refused beside the casters, as before.
- **Where the drawn blades cast** is asked of what casts them (`canopy_drawn_cast`). Under the rays,
  inside `renderer.sward.caster_m` by the instance's origin: `near_field_caster` in `scene.slang`,
  one function on the same operands for the top level's mask, G269's coarser cut and the law, so the
  three cannot disagree about an instance. The radius is named only on the ray path: a rasterized
  picture leaves the field out of its rays' structures whatever the radius. Under the maps, where
  the cascade the surface is looked up in is one the instance's policy casts into, by the lookup's
  own containment test (`canopy_blades_mapped`, to be kept in step with `cascade_visibility`).
  Between the hybrid's rays and its maps the area is blended by the query's own weight.
- **The contact march stays refused**: its reach is per pixel along the sun's line, with no radius
  to mirror.

**Where it is still not right.** (1) *The hand-over is by the mean.* Inside the radius a base is
striped by blades and outside it is one even tone; the means agree and the texture does not, so the
radius can show as a ring, on a sparse kind least. If the walk shows one, the casters' fade (G252)
comes first, and whichever of the two is later changes the one shared test. (2) *Only blades in the
frame's cut cast* (G252's), so near the frame's edge a base loses its casters and keeps the
subtraction: a little bright, by up to the drawn share. (3) *A coarser cut casts* (G269, G274): the
rung carries the near blades' leaf area only as far as its fit does, and the word is the near
blades'. The card's own container (`distance.clusters`) carries the same record, a copy of the near
form's, so a card standing inside the radius has the blades' area taken off and not its own. (4) *A
ray meets blades beyond its own patch* only where those are inside the radius too. (5) *A thin
recipe states a full canopy*: a recipe of `density` 0.25 draws a quarter of the leaves and states
its form's whole canopy, as the ground's bake takes it, so its base darkens as a full stand's, where
a patch thinned by its band stands for a thinner one (L_above, above). The scene's one number does
the same. Whether the cook should scale the canopy by the density is a question for the bake and the
law together, and the flight looks at a thin patch for it.

**The decision its flight takes.** G250's own pair is still owed. If the law is not worth its cost
or its look on the meadow, G304's half in the resolve is not built, and section 59 stands alone as a
record nothing reads; if it is, the second question is this row's: with the casters on at the
owner's radius, the law beside them against the casters alone, on a dense kind and a thin one.

**The floor beside the roots.** The sward's floor folds `exp(−0.5 · canopy LAI)` (about 0.29 at
2.5) into its albedo for all its light and is not under the law, so with the switch on at a low sun
the floor between the roots reads brighter than the roots beside it. The owner will see it on the
walk; it is the far ground's item below.

**What it does not do yet.** *The far ground* (the sward's terrain layer, whose far colour is the
canopy at 10°, and whose near image already folds `exp(−0.5 · canopy LAI)` into the floor's albedo)
is not under the law: the resolve cannot tell a sward's layer from another, and applying the law on
top of the bake would count the canopy twice; the layer's bake and the law have to be taken apart
together (part of the follow-on). *The bounce*, *the backlit sun's estimate* (R177's tier) and *the
reference path tracer* do not take the factor: with the switch on they disagree with the resolve by
it, which is why it is a candidate. *Per mesh*: the canopy's leaf area was one value a frame, where
the forms carry 1.5 to 4 (flora.md, "Near and far"); a cooked sward states its own since G304, where
its recipe asks, and no content asks yet.

**Its cost** (on, to be measured): **off, nothing**. The switch is read when the renderer is
made and keys the resolve's pipelines through bit 31 of the diagnostic word
(`gfx::k_resolve_diagnose_canopy`, set by `resolve_diagnose_word` on every tier), so a renderer made
with the leaf area at 0 draws from pipelines the driver has folded the term out of — no test, no
load, no triangle kept live past the sun's query — as `k_scene_specular` gave back R234's 0.12 ms
(gfx.md, "Specialization constants"). It is a bit of that word and not a ninth constant because
`Specialization` holds eight and the resolve's family sets all eight. The SPIR-V still changes
(the struct's row, the include), so every resolve module compiles anew once. **Raised after the
renderer was made**, the leaf area writes its words each frame into pipelines without the term and
nothing changes until the renderer is made again (a reload, as the other bits of the word); lowered
to 0 after, the words go to 0 and the term returns 1 from its first test. The early compile
predicts the bit from the same tunable (`resolve_diagnose_of`), so a load that keeps it finds its
pipelines compiled. On, three
u32 reads of the motion stream, one square root and one exponential a field-kind pixel. Measured as
a pair on G237's meadow at the owner's settings at 3840 x 2160, the switch at 0 against 2.5, with
the resolve's milliseconds and the board's watts.

**Held by** `domain/gfx/tests/canopy_tests.cpp` (no device: the mirror `canopy_reference.h` against
section 1's table; the f32 form against the mirror) and `systems/renderer/tests/untraced_tests.cpp`
("renderer.sward.canopy_lai darkens a field pixel by its depth in the canopy": off, no contract and
a tip keep their bytes; mid-depth and root darken, the root more, and the shader's factor at both
is the double mirror's within 2 of 255 on the shadow view: the case that holds the shader). G304's,
none run yet: `canopy_tests.cpp`, "a mesh's own canopy less its drawn blades is the whole law beside
their shadows" and "the near casters' test takes a field kind inside the radius and nothing else";
`flora_motion_tests.cpp`, "the meshes' canopies and the resolve block's canopy words" (off, zeros);
`untraced_tests.cpp`, "a mesh that states its leaf area takes the canopy's law beside its casters"
(on the card: the rays inside and outside the radius, a rasterized picture, one cascade and four).
