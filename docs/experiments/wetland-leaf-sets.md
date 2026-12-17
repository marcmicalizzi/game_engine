# A species' leaf set, made by the engine: the wetland's eight (G300, stage 1's page)

Roadmap G300, written 2026-12-14. **Nothing on this page is built or run**: it is the grounding
and the design the row asks for before any code, so that whoever writes stage 1 can write it from
here. The row's motive is the owner's walk of the forest proof of concept: close up, a plant needs
a leaf's picture to read as that plant, and the wetland's reeds read wrongly even from a distance.

What follows: what the wetland generator draws today (from its code), the published description
of each species' leaf, the eye and the screen that size the image, the leaf optics the colour and
the transmission come from and the licences that decided which of its numbers may be taken, then
the design, the cases, the stages, the sources and the owner's questions.

## What the generator draws today

Read from `domain/wetland/src/wetland.cpp` and `container.cpp` at main `4f98caa14`
([wetland](../subsystems/wetland.md), [the G116 grounding](wetland-plants.md)):

- **Two materials.** Material 0, `dead`, flat (0.32, 0.22, 0.105), draws every dead shoot (its
  culm and its blades) *and* every inflorescence (the reed's panicle and its tip cards, the
  cattail's head, the rush's lateral branches, the sedge's spike) and the tussock's crown dome; it
  resolves the pack role `<species>/dead` with `UvLayout::repeats`. Material 1, `live`, flat
  (0.075, 0.22, 0.045), draws every live shoot's blades *and its culm*; it resolves
  `<species>/leaf` with `UvLayout::card`, which makes it alpha-tested at a half when the role has
  an image. Both are double-sided, roughness 0.7, and **declare no foliage optics**: a back-lit
  reed leaf does not glow, where a herb's leaf does ([flora](../subsystems/flora.md#foliage-optics)).
- **A blade** (`Writer::blade`) is a folded ribbon: rows of three vertices (the middle one lifted
  0.16 of the width along the normal, a keel), full width from the base to 0.65 of the length, then
  two triangles to a point; UVs are u 0, 0.5, 1 across and v the row's share of the length, the tip
  at (0.5, 1). Rows 6, 4, 2 by detail rung: 22, 14 and 6 triangles a blade. So the leaf's outline
  is a rectangle with a square base and a short spade point, and with no image it is one flat
  green. A pack's image on it is cut by its alpha, and so is the **live culm**, which shares the
  material: a tube's UVs wrap the image round the culm (u round, v along), so a leaf image with an
  alpha outline would cut holes in every live culm. No pack in the tree names these roles yet.
- **An arrowhead blade** is a fan of six triangles round six outline stations; the stations' UVs
  are their place in a box of the blade's width by its length, but **the fan's centre vertex has
  UV (0.5, 0.5) where its place in that box is (0.5, 0.286)**: an image on it would be pulled
  toward the apex. A defect to mend in the same stage.
- **A floating blade** is a fan of 24, 16 or 10 sectors leaving a 0.32 rad basal sinus, UVs the
  unit disc (centre (0.5, 0.5) at the petiole, the sinus toward v = 1), the pond lily's ellipse
  drawn into the same disc.
- **The far form** is three orthogonal planes baked by flora's CPU baker into a 256-square atlas,
  which samples one image for the "bark" range (material 0's triangles) and one for the "leaf"
  range (material 1's, which `finish()` puts last), by each triangle's UVs, cutting the leaf range
  by its alpha only when the leaf material is alpha-tested (`flora::surface_sample`).

## The grounding

Each row says how far its source was read: **read** (the page itself, tonight), **snippet** (a
search engine's summary of the page; never a number alone), **read there** (on the engine page
named), **recalled** (not used for a number).

### The eight species' leaves

| Species (the generator's form) | Leaf, as described | Source, how read |
|---|---|---|
| reed, *Phragmites australis* | Blades 15–40 cm by 20–40 mm, flat or slightly folded or rolled in, rough to the touch with tiny prickles; sheaths overlapping, off-white to light brown and persisting, or reddish-brown and shredding, in older leaves; ligule 0.4–1.7 mm | Native Plant Trust, Go Botany, *Phragmites australis* (read) |
| | Blade 40–60 by 1–3 cm, leathery, linear, somewhat narrowed at the base and much tapered above to a long, thread-like, rough tip; margins rough above; the blade falls from the ligule | Flora of New Zealand vol. V (2000), Manaaki Whenua – Landcare Research (read) |
| | Apex attenuate, filiform; blades 20–60 cm by 8–32 mm | Kew GrassBase (snippet) |
| | Blades linear-lanceolate to lanceolate, 6–50 mm wide | Watson and Dallwitz, *Grass Genera of the World* (snippet) |
| cattail, *Typha latifolia* | Blade 5–29 mm wide, flat or rolled in at the edges, no transverse septa; spikes 20–30 mm thick in fruit (24–36 in the key) | Go Botany, *Typha latifolia* (read) |
| | Leaves flat, convex on the back, over about 2.5 cm wide; plant 0.9–3.0 m | USGS wetland plant identification (snippet) |
| | Tall flat slender leaves, green on both sides, pointed tip | University of Washington Bothell wetland pages (snippet) |
| sedge and tussock, *Carex stricta* | Blades 4–6 mm wide, flat or M-shaped with two prominent side veins; smooth or rough; basal sheaths prominently ladder-fibrillose; tussocks on seasonally flooded sites, spreading on drier ones | Go Botany, *Carex stricta* (read) |
| rush, *Juncus effusus* | No blade, or a tooth: the leaves are basal sheaths; the culm 1–2.5 mm thick at its middle, round, smooth near the tip, with about 30–60 fine lengthwise striations that hardly show until it dries (subsp. *solutus*); the inflorescence seemingly lateral | Go Botany, *Juncus effusus* (read) |
| arrowhead, *Sagittaria latifolia* | Blade to 305 mm long, 20–170 mm wide, sagittate (lobed at the base, the lobes pointing back); lateral veins parallel or arched toward the tip; petiole 65–510 mm; never floating leaves | Go Botany, *Sagittaria latifolia* (read; the apex is given as either acute or rounded, not decided for the species) |
| water lily, *Nymphaea odorata* | Blade 50–400 mm, orbicular or ovate, an evident basal sinus, entire margin, rounded apex; lateral veins radiating from the base, 6–27 on a floating leaf; underside purple or sometimes green | Go Botany, *Nymphaea odorata* (read) |
| pond lily, *Nuphar variegata* | Blade 70–350 by 50–250 mm, oblong or ovate, rounded apex, entire; a narrow closed basal sinus 39–59 % of the midrib's length; lateral veins branching off a central vein at intervals; petiole flattened above, often winged | Go Botany, *Nuphar variegata* (read; the sinus from the Flora Novae Angliae key it quotes) |

Where they disagree: the reed's width (20–40 mm in New England, 10–30 mm in New Zealand, 8–32 mm in
GrassBase) — the profile's 30 mm sits in all three but GrassBase's, and stays; the cattail's apex
(pointed, a snippet; the floras read do not say) — the design takes a short, blunt-pointed taper,
since every source calls the blade a strap and none calls its tip attenuate. **Not found in what
was read**: whether the reed's midrib shows (the New Zealand flora describes no midrib; the row's
acceptance asks for one, and a pale midrib is the common grass form, recalled), any vein count of
the reed, cattail or sedge, the arrowhead's lobe proportions, and each species' leaf colour.

### How fine the veins are

A grass leaf's longitudinal veins stand about 0.27 mm apart in C3 species and 0.11 mm in C4
(Crookston and Moss 1974, *Crop Science*, abstract as a snippet; the reed, cattail, sedge and rush
are all C3). So a reed blade 30 mm wide holds about a hundred veins, each about a texel of any
image this page can afford: drawn one a line, they alias into moiré down the mip chain. In grasses
most of those are small veins between fewer large ones (recalled, the common anatomy); the image
draws the large ones and the midrib, and lets the rest go (below, "Venation by kind").

### The eye and the screen

The image is sized by the leaf on the owner's screen, close up: **3840 × 2160 with the engine's
55° vertical field of view** (`renderer::ViewSet`'s default), so 1080 / tan 27.5° = **2,075 pixels
a radian** at the centre; the **crouched eye at 1.1 m** ([crouch grounding](crouch-grounding-2026-11-17.md)),
which puts an emergent's leaves within half a metre of the eye in a stand, and a floating leaf no
nearer than about 1.2 m (the eye over the water from the bank). A leaf of size *s* at distance *d*
spans about 2,075 *s* / *d* pixels.

| Species | Leaf (profile) | Near distance | Across | Along |
|---|---|---|---|---|
| reed | 0.30 m × 30 mm | 0.5 m | 124 px | 1,245 px |
| cattail | 1.4 m × 18 mm | 0.5 m | 75 px | 5,810 px (most of it off the screen) |
| sedge, tussock | 0.7 m × 5 mm | 0.5 m | 21 px | 2,905 px |
| rush (the culm) | 0.75 m × 9.4 mm round (3 mm thick) | 0.5 m | 39 px round | 3,110 px |
| arrowhead | 0.22 m × 0.12 m | 0.6 m | 415 px | 760 px |
| water lily | 0.25 m round | 1.2 m | 432 px | 432 px |
| pond lily | 0.28 × 0.20 m | 1.2 m | 346 px | 484 px |

**A ceiling the format sets**: a UV reaches the GPU as a half float ([flora](../subsystems/flora.md#materials),
"Precision"), whose step just under 1 is 2^-11, one texel of a 2,048-texel image. So no leaf image
is longer than **2,048 texels** along a UV axis that runs 0 to 1.

### The leaf's optics

**The model.** PROSPECT (Jacquemoud and Baret 1990; PROSPECT-4 and 5, Féret et al. 2008;
PROSPECT-D, Féret, Gitelson, Noble and Jacquemoud 2017, *Remote Sensing of Environment* 193:204,
which adds anthocyanins and keeps brown pigments for senescent leaves) takes a leaf as a stack of
*N* absorbing plates (Allen's plate model generalised; *N* − 1 is the void area between cell
layers). Each plate absorbs by k(λ) = Σ C_i K_i(λ) / N over its constituents — chlorophyll a+b,
carotenoids and anthocyanins (µg cm⁻²), brown pigments (arbitrary units), water (equivalent water
thickness) and dry matter (mass per area) — so its own transmission is τ = (1 − k) e^(−k) +
k² E₁(k); its faces transmit by Fresnel's law for a refractive index n(λ), averaged over a cone of
incidence; and the stack's reflectance and transmittance follow from one plate's by Stokes' closed
form. A dead leaf in the same model has its chlorophyll near zero, its water near zero standing
dry, and brown pigments up. **How far read**: the form above is as the engine's own pages give it
([leaf faces](leaf-faces-and-reconfiguration-grounding.md#prospect-and-the-two-faces),
[foliage](foliage-two-sided-light.md#what-the-literature-says)) and as search summaries quote the
implementations; **the papers themselves were not read tonight** (the PROSPECT-D copy on HAL refused
an automated reader; the PDFs of Féret et al. 2008, Jacquemoud and Baret 1990, the PROSPECT-PRO
preprint and Jacquemoud and Ustin's chapter did not parse). A grassland study (2021, title and a
search summary only) found PROSPECT-5 and PROSPECT-D poor at non-photosynthetic grass leaves and a
version recalibrated on senescent to decomposed leaves (PROSPECT-5M, Proctor, Lu and He 2017, not
read) better: the dead leaf is where the model is weakest.

**Its constants.** K_i(λ) and n(λ) are tables, 400 to 2,500 nm a nanometre, which the papers give as
figures and their implementations as data files. **No table was taken** (the licences, below): the
model's form can be written from the papers; its constants cannot be taken from any copy whose
licence was read tonight. So the design below carries the leaf's colour and transmission as
recipe numbers now, and runs the model when a table under a licence ADR-0014 admits is found (owner
question 3).

**What the numbers are meanwhile** (all linear albedo):

| What | Value | Source |
|---|---|---|
| A fresh leaf: blue and red 0.04–0.06, green 0.10–0.15 | the engine's live leaf, **(0.055, 0.12, 0.035)** r, g, b, `k_sward_leaf_albedo` | stated band means inside Asner 1998 and Jensen 2007's ranges ([grass sward](grass-sward.md), read there) |
| C3 grass leaf, 400–700 nm mean | reflectance 0.05; crops 0.08 reflect and 0.05 transmit | Majasalmi and Bright 2019, *Geosci. Model Dev.* 12:3923, CC BY 4.0 ([grass kinds §7](grass-kinds.md#7-light-through-a-blade), read there) |
| A grass blade's transmission as a share of its reflectance | **0.8** (0.63 to 1.0 by the same paper), `geometry::k_grass_blade_transmission` | the same |
| Broadleaf deciduous temperate, 400–700 nm | reflectance 0.08, transmittance 0.06 (0.75 of it) | the same paper ([foliage](foliage-two-sided-light.md#what-the-literature-says), read there) |
| A standing dead grass canopy | (0.16, 0.135, 0.085) r, g, b | stated band means, [grass sward](grass-sward.md) (read there): a canopy's, darker than one dead leaf |
| One dead reed, cattail or sedge leaf | **not read**; the generator's placeholder (0.32, 0.22, 0.105) stands, marked not verified | — |

**Taken by the design**: the monocots' live blade the engine's live leaf (0.055, 0.12, 0.035); a
floating or arrowhead leaf the same shape raised to the broadleaf's mean, × 8/7, **(0.063, 0.137,
0.040)**; transmission **0.8** for every leaf material (the grass blade's and flora's broadleaf's
rule; a lily pad's 0.75 is within a fifteenth, the byte's step); the dead leaf the placeholder, not
verified. Roughness has no source read for these species and is a stated choice: a live blade
0.55, a dead one 0.8, a floating leaf's waxy upper face 0.35 (the spray's needle is 0.5).

## Licences

| Source | What it holds | Licence, as read | Taken |
|---|---|---|---|
| `jbferet/prospect` (R, the PROSPECT-D authors' package) | the model and its K_i, n tables | GPL-3.0 in the repository's sidebar and licence section; its README badge says MIT — inconsistent, and GPL-3.0 is what the repository declares | **nothing** (ADR-0014 excludes GPL) |
| PEcAnRTM (R) | PROSPECT-D's tables, read from a Fortran data file of the original distribution | NCSA (the repository); the data's upstream terms not read | **nothing**: NCSA is not on ADR-0014's list, and the data is a copy whose own terms were not read |
| ToolsRTM (WUR, R and Python) | `dataSpec_PDB`, `dataSpec_PRO` | none stated on the pages read | **nothing** |
| `ccrtm` (CRAN) | `data_prospectd` | none on the data's page; the package's not read | **nothing** |
| The PROSAIL site of the model's authors (IPGP) | the original code and tables | not read: the server refused the connection | **nothing** |
| Majasalmi and Bright 2019 | band means by plant type | CC BY 4.0 (read in G237) | the means above, cited |
| Go Botany (Native Plant Trust) | the species' descriptions | text all rights reserved | facts and figures only, in this page's own words |
| Flora of New Zealand (Landcare) | the reed's description | copyright Manaaki Whenua; terms page not read | facts and figures only, in this page's own words |

## The design

### One image a species, live and dead side by side

A leaf set is **one image holding the species' live leaf and its dead leaf side by side** (the
*pair*): u 0 to 1/2 the live, 1/2 to 1 the dead. One image, not two roles, because the far form's
baker draws the whole leaf range from one image, and because a material's foliage optics and its
alpha mode are one per material: two leaf materials would need a second leaf range in flora's
baker, which is not this row's to change. Each half carries the leaf as drawn **in the frame the
generator's UVs already use for that form**, so the geometry decides the outline and the image
fills it:

| Form | Species | The frame of one half | Outline |
|---|---|---|---|
| `blade` | reed, cattail, sedge, tussock | the blade's own: u across the blade's local width (0 and 1 its margins, 1/2 the midrib), v from base (0) to tip (1) | in the triangles (next section); the half is full of leaf |
| `culm` | rush | u round the culm, v along it | none: a tube |
| `sagittate` | arrowhead | a box of the blade's width by its length, as today's stations | in the triangles, 14 stations; colour dilated past it |
| `pad` | water lily, pond lily | the unit disc, the petiole at the centre, the sinus toward v = 1 | in the triangles (the fan); the half's disc filled to its rim |

In the blade frame **a monocot's parallel veins are columns**: they converge on the apex in the
world, and the frame converges with them, so each vein is a constant u and the midrib u = 1/2.
That is what makes this frame right for these four, and it is why a blade's half needs no alpha:
every texel the blade's UVs reach is leaf.

**The alpha is written all the same**, as the outline of the leaf in its frame (all ones in a
blade or culm half; the true outline in a sagittate or pad half), and the colour beyond it is the
leaf's own (as the spray's is), so a later consumer that draws a card can cut by it, and a pack
that supplies a pair keeps the contract.

**Gutters.** The two halves meet at u = 1/2 and wrap at 0 and 1 under the material's repeating
sampler, so a blade's u is laid in [g, 1/2 − g] or [1/2 + g, 1 − g] with g two texels of a half at
level 0. *Traded:* at the fourth mip and below the live and dead halves bleed into each other's
margins by a texel; a blade there is a few pixels across.

**Variation for free.** Each blade's u is mirrored about its half's centre by one bit of its
shoot's stream, so two neighbouring leaves are not the same picture the same way round. A second
variant a half would cost the image's width again (owner question 4).

### The outline in the triangles

**A blade's rows follow its outline** instead of holding full width to 0.65 of the length. The
outline is a width w(t) over the length's share t:

w(t) = W · b(t) · a(t), with b(t) = β + (1 − β) s(t / t_b) at the base (s the smoothstep, 1 past
t_b) and a(t) = ((1 − t) / (1 − t_s))^γ past the shoulder t_s (1 before it).

γ below 1 is a blunt tip, 1 straight, above 1 a long drawn-out one. The rows stand at t = r / R for
r = 0 to R − 1 (R the rung's 6, 4 or 2) and the tip vertex at t = 1, each row's three vertices at
−w/2, the keel (lifted 0.16 w) and +w/2: **the same vertices and triangles as today, 22, 14 and 6 a
blade**, so no budget moves. The material is **opaque**: no alpha test, no masked raster variant,
no opacity micromap for any near triangle of the stand.

| Species | β (base width) | t_b | t_s (shoulder) | γ | Grounded on |
|---|---|---|---|---|---|
| reed | 0.55 | 0.06 | 0.40 | 1.8 | narrowed at the base, much tapered above to a thread-like tip (New Zealand flora, read; GrassBase, snippet) |
| cattail | 1.0 | — | 0.85 | 0.8 | a strap from a sheathing base to a short pointed tip (Go Botany read; the tip a snippet) |
| sedge, tussock | 0.8 | 0.05 | 0.55 | 1.5 | a linear blade, tapering (the apex not stated in what was read: a choice) |
| today's, for comparison | 1.0 | — | 0.65 | 1.0 | — |

At detail 0 the reed's rows then stand at widths 0.55, 1.0, 1.0, 0.72, 0.35 and 0.10 of W, a
point at the tip. *Traded:* six rows draw the thread-like last tenth as one triangle; a reed tip at
half a metre is a few pixels wide there, and a seventh row would cost four triangles a blade, 224 a
reed of 8 shoots.

**The arrowhead** keeps its fan, with **14 stations** on a sagittate outline (an ovate terminal
lobe, two basal lobes pointing back, a sinus between them; today's six proportions as its frame)
and its centre vertex at its true place in the frame: 14 triangles a blade at detail 0 where today
draws 6, the stand 262 triangles where it was 198, against a budget of 4,000. **The floating
blades** keep their fans; the half's disc is filled to its rim and its sinus filled with leaf, so
the fan's chords never reach a texel that is not leaf.

### The wetland's materials after it

| Material | Draws | Role and layout | Optics |
|---|---|---|---|
| 0 `dead` | the inflorescences, the reed's panicle and its cards, the tussock's crown | `<species>/dead`, `repeats`, opaque, as today | none |
| 1 `leaf` | every blade and floating blade, live (the pair's left half) and dead (its right), **and every culm**, on the base eighth of its shoot's half (a culm is clothed in its leaves' sheaths) | `<species>/leaf`, the pair, `repeats` (no transform, **opaque**) | transmission 0.8, whether or not a set applies |

The culm moves into the leaf material because, wrapped on a strip of its own half's base, it draws
the sheath's colour and its veins lengthwise; the rush's half is its culm. The dead material keeps
the parts that are a head or litter, never a leaf. **The far form's baker is unchanged**: material
1 is the leaf range, as it was, and it is opaque, so the baker draws it uncut.

### Each image's size

**Texels a half = the power of two nearest the leaf's pixels at its near distance**, at least 32
across, at most 2,048 along:

| Role | Half (across × along) | Image | Texels | Resident (BC7 + BC5 + BC4, with mips) |
|---|---|---|---|---|
| `reed/leaf` | 128 × 1,024 | 256 × 1,024 | 262,144 | 0.87 MB |
| `cattail/leaf` | 64 × 2,048 | 128 × 2,048 | 262,144 | 0.87 MB |
| `sedge/leaf`, `tussock/leaf` | 32 × 2,048 | 64 × 2,048 | 131,072 each | 0.44 MB each |
| `rush/leaf` | 32 × 2,048 | 64 × 2,048 | 131,072 | 0.44 MB |
| `arrowhead/leaf` | 512 × 1,024 | 1,024 × 1,024 | 1,048,576 | 3.5 MB |
| `water_lily/leaf`, `pond_lily/leaf` | 512 × 512 | 1,024 × 512 | 524,288 each | 1.75 MB each |
| **all eight** | | | 3,014,656 | **10.0 MB**, only for the species a scene draws |

Resident is 2.5 bytes a texel (BC7 colour and alpha 1, BC5 normal 1, BC4 roughness 0.5) times
4/3 for the chain, the texture build's own forms ([texture](../subsystems/texture.md)); the height
image is carried and not uploaded. A reed seen across 128 texels at half a metre is one texel a
pixel; at 2 m it is the second mip. *Traded:* the cattail and the sedge are held to 2,048 along by
the half float, 0.68 and 0.34 mm a texel, where their width has 0.28 and 0.16 mm: a vein runs along,
so the coarser axis is the one that changes least.

### The kind in matgen

A seventh kind, **`leaf`** (`Kind::leaf = 6`), in `domain/matgen/src/leaf.cpp`, beside the spray:
one image, not a tile, with an outline. Its recipe, `engine.matgen.Leaf` (whole numbers, as every
recipe), a field `leaf: Leaf @since(5)` on `Set`, and `tile_mm` the leaf's length (as a spray's is
its card's):

| Field | Unit | What |
|---|---|---|
| `form` | `LeafForm` | `blade`, `culm`, `sagittate`, `pad_radial`, `pad_pinnate` |
| `texels_across` | texels | a half's width; `Set::texels` is the image's length; both powers of two, 32 to 2,048 |
| `width_um` | µm | the leaf's widest (a culm's circumference), for vein spacing in the world |
| `midrib_permille` | of the width | the midrib's width; 0 none (cattail) |
| `side_veins` | count | prominent veins either side of the midrib (the sedge's two) |
| `major_vein_um` | µm | spacing of the large veins drawn; none narrower than four texels |
| `vein_relief_um`, `vein_tone_permille` | µm, of the albedo | a vein's ridge in the normal map, its tone against the lamina |
| `radial_veins`, `fork_permille` | count, of the radius | a radial pad's primaries and where they fork |
| `lateral_veins` | count a side | a pinnate pad's or the arrowhead's |
| `sinus_permille`, `lobe_permille`, `lobe_deg` | of the length, of the terminal lobe, degrees | the pad's sinus depth, the arrowhead's basal lobes |
| `live_r_permille`, `_g_`, `_b_` | linear albedo | the live leaf (optics, above) |
| `dead_r_permille`, `_g_`, `_b_` | linear albedo | the dead leaf |
| `base_pale_permille`, `base_mm` | of the albedo, mm | the paler sheath end of a blade |
| `tip_brown_permille`, `tip_mm` | share, mm | a live blade's browned tip |
| `splits`, `spots_permille` | count, share | the dead half's lengthwise splits (drawn dark, not cut) and spots |
| `tone_permille` | ± of the albedo | the lamina's tone noise |
| `live_roughness_permille`, `dead_roughness_permille` | | roughness |
| `transmission_permille` | of the reflectance | written to the pack role's `transmission` |
| `relief_um` | µm | the lamina's own relief |

**Venation by kind.** *Blade*: the midrib a constant-u ridge, paler by `vein_tone`; large veins at
`major_vein_um` (the reed's about 1.5 mm, 20 across its 30 mm; the cattail's 1.5 mm, 12; the sedge's
two side veins and the keel, its M); nothing finer. *Culm*: the rush's striations as eight
shallow grooves round (30–60 are described, about 0.2–0.3 mm apart on a 3 mm culm, a texel each at
32 round: drawn at four texels and fewer, faint live and stronger dead, which is what drying does).
*Sagittate*: primaries from the petiole's junction arching to the apex and into each basal lobe.
*Pad, radial* (water lily): primaries from the petiole's point to the rim, forking once. *Pad,
pinnate* (pond lily): a midrib from the sinus's base to the apex, laterals leaving it at intervals
and curving to the margin. Every vein a ridge in the height (so the normal), never a step; every
stroke at least four texels wide, the spray's rule ([matgen](../subsystems/matgen.md#spray-sets)).

**The defaults** join `default_sets()`: `reed/leaf`, `cattail/leaf`, `sedge/leaf`,
`tussock/leaf` (the sedge's recipe from its own seed), `rush/leaf`, `arrowhead/leaf`,
`water_lily/leaf`, `pond_lily/leaf`. `SetStats` gains the share under the outline and the veins
drawn. **`k_matgen_version` 12 → 13**: no other kind's images move; every set's key does, since
the recipe's text carries the new field (as the spray's did).

**Rectangular images.** `SetImages` gains a height beside `size` (its width), every other kind
keeping them equal; the command writes each map's own width and height into `pack.json` (its map
entries already carry both) and the role's **`transmission`** from the recipe, which
`materials::apply_set` already writes into a two-sided material's alpha word. The texture build and
the baker read width and height apart already.

### What each generator reads

**Stage 1, the wetland.** `near_materials` resolves `<species>/leaf` for material 1 with
`UvLayout::repeats` (opaque) instead of `card`; a pack that supplies the role supplies a pair in
these frames (the contract, written on [wetland](../subsystems/wetland.md)); the roles are read by
the wetland alone (the meadow's *Carex nigra* and *Juncus effusus* are species of their own names).
The blade writer lays u in its half by the shoot's live or dead state and mirror bit, and widths by
the profile's outline numbers, which live in a table beside `k_profiles` (the size-table's 28-byte
`Profile` does not grow). **Stage 2, shrub growth and the ferns**: a simple broadleaf form (ovate to
elliptic, pinnate venation) and a compound frond, drawn on **cards cut to their outline**: the
card's quad becomes the outline's polygon of six to ten vertices circumscribing the alpha, still
alpha-tested, so the test discards a sliver instead of the card's corners and most of its
micromap's triangles are wholly opaque (the bake's special index, no data). **Stage 3** the
meadow's forbs and sedges; **stage 4** the trees' broad leaves. Each stage's species are its
generators' own lists.

### What it costs

- **Triangles**: none more for the blades; the arrowhead stand 198 → 262 of its 4,000.
- **Texture memory**: 10.0 MB resident for all eight, shared by every instance; per species above.
- **Alpha and micromaps**: none for any near triangle of a stand (today a pack's leaf role makes
  every live blade alpha-tested). The far form's six triangles keep their mask, as today.
- **The resolve**: a stand's pixels take three texture reads they did not; and a closed scene whose
  only two-sided material was the wetland's now declares foliage optics, so its pipelines compile
  the foliage lines that R177 measured at about 0.03 ms on the rock field at 3840 × 2160
  ([renderer](../subsystems/renderer.md#foliage-lit-from-both-sides)). The frame time and the
  micromaps' size beside the flat fallback's are the acceptance's to measure, at the build.
- **Build**: the eight images are 3.0 million texels; at matgen's measured rates (about a second a
  million texels for the simpler kinds, [matgen](../subsystems/matgen.md#what-it-measured)) a few
  seconds, once.

### Same bytes everywhere

The kind follows matgen's rules: hashes, integers, IEEE `+ - * /`, `sqrt`, `floor` and `det::`; the
outline's power is `det::exp(γ det::log(x))` for x > 0 and 0 at x = 0; single-threaded. The
wetland's row widths are the same formula in the same arithmetic. Pins: the eight images' hash at
reduced size on MSVC, and the Linux containers' `-Filter "matgen|wetland|engine_content"` to
reproduce them, at the build.

### What does not move

Every other matgen kind's images (their keys move with the recipe type); flora, its baker and its
pins; the renderer; the texture build; a scene with no wetland plant, to the byte. The wetland's
keys and container pins all move (**`k_wetland_version` 5 → 6**): its geometry, its materials and
its optics change.

### The cases

| Part | A case that holds it | The case that catches it done wrongly |
|---|---|---|
| the leaf kind | its defaults' images pinned by hash | a blade half's mean albedo is its recipe's to 2 % (catches a background mixed into the leaf) |
| the pair | the live half's bytes do not move when only the dead fields change | the gutter's texels are leaf-coloured (catches a wrap bleeding the other half) |
| venation | the midrib column is the palest of its rows | no stroke narrower than four texels (the spray's measure) |
| the outline in triangles | each row's half-width is w(t)/2 to a micrometre; 22, 14, 6 triangles a blade | the reed's widest row is not its base row (catches the old rectangle) |
| the materials | every live blade's u lies in the left half and every dead one's in the right, every culm's v in its half's base eighth | material 1 is opaque and declares transmission 0.8 with a generated pack and with none (catches `card` applied) |
| the arrowhead | its centre vertex's UV is its frame position | the same, which today's (0.5, 0.5) fails |
| the far form | its coverage is the measured one, as today | a pixel of the leaf range is drawn from the pair, not the flat colour |
| the renderer | a reed stand with generated sets bakes no micromap for its near triangles | the same count, which a `card` apply makes nonzero |
| determinism | the wetland's container sections pinned, MSVC, Clang and GCC alike | the matgen pins re-taken on a second toolchain |

### The stages, in order

1. **The kind** (matgen: `leaf.cpp`, the schema's `Leaf` and `LeafForm`, the defaults, rectangular
   `SetImages`, the command's widths and `transmission`). Needs nothing; its pins are its own.
2. **The wetland's blades and culms** (the outline, the materials, the pair, the optics
   declaration, `k_wetland_version` 6), with the reed, cattail, sedge, tussock and rush sets. Needs
   stage 1's defaults to judge, none of its code. **Acceptance of the row's stage 1**: a reed stand
   with no pack draws tapered leaves with a midrib and dead leaves of their own; the same seed the
   same bytes on every toolchain; the stand's frame time and micromaps' size beside the flat
   fallback's.
3. **The broad forms**: the arrowhead's 14 stations and its centre's UV, the two pads' halves.
4. **The pigments**: `leaf_optics` in matgen, PROSPECT-D's form in `det` arithmetic over the
   renderer's three bands, when a constants table under an admitted licence exists; the recipe's
   colours become contents (chlorophyll, carotenoids, brown pigments, water, dry matter, N) and the
   live and dead halves one species' two states of it. Every pin of the kind moves once.
5. The row's later stages: shrub growth and ferns (cards cut to the outline), the meadow, the trees.

### Where the research and the budgets were traded

The veins: a hundred are described, twenty drawn. The reed's thread-like tip: one triangle. The
image's length: held to 2,048 by the half float, the sedge's and the cattail's veins coarser along
than across. One leaf a half for every blade of a species, mirrored, not one a blade. A dead leaf's
splits drawn dark and not cut, so the stand has no mask. The pigments: measured band means until the
model's constants can be taken.

## Sources

**Read**: Go Botany's pages for the seven species above; the Flora of New Zealand's *Phragmites
australis*; the repository pages and licence statements of `jbferet/prospect`, PEcAnRTM, ToolsRTM's
two data pages and `ccrtm`'s data page; Villa et al. 2021's preprint (*Plant Methods* 17:115), in
part, which gives no pigment or reflectance number for the wetland species it measured
(*Phragmites*, *Nuphar*, *Nymphaea*) in its text. **Read there** (the engine's pages): Majasalmi and
Bright 2019; Asner 1998 and Jensen 2007's ranges; Hovi et al. 2022. **Snippet**: Kew GrassBase,
Watson and Dallwitz, USGS and University of Washington Bothell's cattail pages, Crookston and Moss
1974, the 2021 grassland PROSPECT study. **Not read** (no number of theirs is used): Féret et al.
2017 and 2008, Jacquemoud and Baret 1990, Jacquemoud and Ustin's chapter, Féret et al.'s
PROSPECT-PRO preprint, Proctor, Lu and He 2017, the PROSAIL site, LOPEX93 and ANGERS (licences
unread), the USGS spectral library version 7 (public domain as a US government work, but its spectra
come as archives, which nothing here downloads).

## Questions for the owner

1. **How sharp a leaf is at arm's length.** Each image sized for one texel a screen pixel at half a
   metre from a crouched eye costs about 10 MB of the card for all eight species (only those a scene
   draws); half that density costs about 2.5 MB, the veins and the midrib soft from closer than about
   a metre and the same from two metres on. *Recommended: the full size.*
2. **Dead leaves' tears.** Opaque blades, their outline the triangles, splits drawn as dark lines:
   no alpha test and no micromap for the stand. Or dead leaves cut by alpha with real tears and
   ragged tips: every dead blade alpha-tested, its micromaps in the scene's budget, the masked raster
   path for them. *Recommended: opaque now; tears as a later choice if a close look asks for them.*
3. **The colour from the pigment model.** The model's constants were found only in copies whose
   licences exclude them or say nothing. Build stage 1 now with measured band means (the live leaf
   grounded, the dead leaf a marked placeholder) and the model when a licensed table is found; or
   hold the colour until then. *Recommended: build now.*
4. **More than one leaf a species.** One live and one dead leaf a species, mirrored blade to blade;
   or two of each, a stand's leaves varied in their browned tips and spots, at twice the image's
   width (about 20 MB for all eight). *Recommended: one now.*
5. **Seasons.** One state, summer's green with its standing dead; or an autumn pair beside it, a
   scene choosing one, a second image per species when a scene uses both. *Recommended: summer now.*
