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
| **(c)** a contact shadow | the sun's line marched through the visibility buffer from a blade or the ground near the eye | blade on blade, blade on ground, grass on what stands in it | yes: the buffer is this frame's pose | none past its reach; no new step at the near band (it marches whatever is drawn) | yes: every tier has the visibility buffer |
| **(d)** blades as casters near the eye | the sward's instances inside a radius met by the lights' rays | everything the drawn blades really shadow | exactly | none past the radius | nothing (no rays; the cascade at rest stands) |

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
  into the top-level record of an instance whose flags hold the policy's untraced-at-rest pair (the
  sward's and the meadow drift's `{false, 1, true}`; a water body is untraced with no rest pose and
  never takes it) and whose origin is nearer the eye than the radius
  (`gfx::TlasReferenceParams::field_caster_m`, the block 120 → 128 bytes). Every light's ray then meets
  the clusters the ray path built from this frame's pool blocks. Only `--raster rt` (and the
  reference renderer's frame) has them.
- **(c)** `renderer.sward.contact_m` (metres, default 0), `contact_steps` (16), `contact_thickness_m`
  (0.03), `contact_reach_m` (30): `sward_contact` in `visibility_resolve.slang`, multiplied into the
  sun's visibility in the shaded and the shadow views. A receiver is a field-kind pixel or a terrain
  layer's within the reach; the march takes `steps` samples over the length towards the sun, each
  projected into this view's visibility buffer, and a sample behind a **field-kind** surface by at most
  the thickness takes the sun away (an occluder of any other kind is the rays' or the maps' already).
  The start is offset by a pixel's interleaved-gradient noise, so a miss between steps is noise and
  not a band. `gfx::ResolveParams` 624 → 640 bytes.

## 5. Measurements

See the row's hand-back on the roadmap; filled in below when taken.
