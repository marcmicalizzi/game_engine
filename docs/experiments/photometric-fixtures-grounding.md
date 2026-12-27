# A fixture's light: photometric webs and rectangle and disc lamps, grounded and staged

Roadmap R250 (2026-12-11; the rest of the Toronto proof of concept's gap G-T26, after R239's
cone). **Read and derived by hand, nothing built, run, computed by a script or measured**: this
page has what was read and how far, what a photometric file holds and how a renderer reads it,
what the roadway standards measure and which of it the engine can check, the near field of a
rectangle and a disc and the published real-time forms for it, where a web and a shape would enter
the lamp and the resolve, what each costs a light and a pixel as an estimate, and the stages as
rows (R389, R390). The rules that follow go on the renderer's page when a stage lands; the lamp as
it is today is [renderer](../subsystems/renderer.md#lamps), with R239's cone and its note on what
a photometric file would need ([a lamp that throws its light one way](../subsystems/renderer.md#a-lamp-that-throws-its-light-one-way)).
Its neighbours: [the line light](line-light-grounding.md) (R333: a tube, the LTC table this page
shares) and [many lamps](many-lamps-grounding.md) (R249: the room, a head's reach, EN 13201's
classes).

## The question

A lamp is a point or a spot. The Toronto session's cobra heads are spots straight down (70° and
85°, 2,571 cd; its `GAPS.md`, G-T26, read as text only), and a round cone peaks at the nadir, where
a real road head throws its peak **along the street**: the session measured **3.0 lux half way
between poles 35 m apart against the 12 to 17 lux** it reads RP-8 as asking of a major road with
high pedestrian conflict. Its other half is the near field: a lamp standing for a large source (a
screen, a run of shop window) is a point whose `1/d²` puts a hot spot on the nearest wall
(`s7-sankofa-sw`, beside a screen). So two things are asked: **a fixture's candela distribution**,
the photometric web a maker publishes, and **lamps with an area**, a rectangle and a disc, whose
light near them is not a point's. Nothing here keys on a city: an office's troffers, a stadium's
floods, a car's lamps and a phone's screen are the same two things.

## What was read

**How far each source was read.** The fetch tool turns a page into text and answers through a
small model, so "read" means the page passed whole through that tool and its account was read; a
PDF is **not read** (none was fetched, so none was saved); a search engine's snippet or somebody
else's account is **secondary**. No number below comes from a source not read unless it is marked
secondary, and none from code whose licence was not read first. **No photometric file was fetched
or opened**: every figure for a fixture below is derived here or is the Toronto session's.

| Source | Read how | Licence | What it says that matters here |
|---|---|---|---|
| Autodesk, 3ds Max 2015 help, "IES Standard File Format" (describes LM-63-1991) | Through the fetch tool, whole | No notice on the page; nothing copied | ASCII, lines under 132 characters; keyword lines, `TILT=`, then the lamp line (lamps, lumens a lamp **or −1 for absolute photometry**, a candela multiplier, the counts of vertical and horizontal angles, a type, the units of the opening, 1 feet or 2 metres, its width, length and height), then the vertical angles, the horizontal angles, and the candela **a horizontal plane at a time, vertical angles ascending**. **Type C**: vertical angles from the nadir (0°), 0 to 90 for a downlight, 90 to 180 for an uplight, 0 to 180 otherwise; horizontal angles start at 0, and **the last one is the symmetry**: 0 axially symmetric, 90 each quadrant, 180 a plane, past 180 to 360 none, any other value invalid. Nothing on interpolation |
| AGi32 Photometric Toolbox help, "IESNA LM-63 Format" (LM-63-2002) | Through the fetch tool, whole | Page states none | `TILT=NONE`, `INCLUDE` (three lines of lamp-to-luminaire geometry and angle–multiplier pairs follow) or a file; the line after the dimensions is ballast factor, ballast-lamp factor, input watts. Nothing on shapes or interpolation |
| A secondary guide on IES files (lighting.exchange) and an ANSI webstore listing | **Secondary** (a search engine's account); the standard itself, ANSI/IES LM-63-19, **not read** (sold by IES; the 2002 preview is a PDF) | — | Width is across the opening in the 90–270 plane, length in the 0–180 plane; **a negative width names a circular opening**; LM-63-19 is the fifth and stated last revision, TM-33 (XML) its successor. Nothing taken as a rule: the engine names a lamp's shape itself (below) |
| AGi32 Photometric Toolbox help, "EULUMDAT file format" | Through the fetch tool, whole | Page states none | Cites Stockmar's proposal (*Licht '90*, 1990) and EULUMDAT/2 (CIBSE 1998). Fields in order: type `Ityp` (0 point no symmetry, 1 symmetric about the vertical axis, 2 linear, 3 point other), symmetry `Isym` (0 none, 1 vertical axis, 2 the C0–C180 plane, 3 the C90–C270 plane, 4 both), `Mc` C-planes over 0–360 (usually 24 interior, 36 road), `Dc` their spacing (0 uneven), `Ng` and `Dg` the γ angles; luminaire and **luminous area** length (or diameter) and width (**0 for circular**), the luminous area's heights at C0, C90, C180, C270, in mm; downward flux fraction, light output ratio, a conversion factor, the tilt during measurement; lamp sets (a **negative count for absolute photometry**, total flux, colour, CRI, watts); direct ratios; the C angles; the γ angles; **intensities in cd/klm**. Which C-planes each `Isym` stores: not stated |
| Stockmar's proposal itself (*Licht '90*, 1990) | **Not opened**: proceedings, no open copy found | — | Its author and year are AGi32's help's (the row above). That the format has no DIN, EN or CIE standing is an encyclopaedia's statement (Wikipedia, "EULUMDAT") with no primary found; nothing rests on it |
| DIAL, "EULUMDAT format" (the support pages of DIALux evo, evo.support-en.dial.de) | Through the fetch tool, whole, 2026-12-23 | No terms on the page; the layout taken, no text | The thirty fields one a line in order, the lamp-set lines 26a to 26f each `n` values wide as AGi32's table gives them (so the sets come field by field), and which planes each symmetry indicator stores: `Isym` 0 planes 1 to `Mc`, 1 plane 1, 2 planes 1 to `Mc`/2 + 1, 3 a run of `Mc`/2 + 1 from 3`Mc`/4 + 1, C270 through C0 to C90, 4 planes 1 to `Mc`/4 + 1: the rule `parse_eulumdat` follows, first read in an encyclopaedia (R389, 2026-12-14), and the two agree. The intensities are `Ng` × 6 characters a C-plane, which supports a plane at a time; γ ascending inside a plane is still assumed |
| AGi32 Photometric Toolbox help, "EULUMDAT file format", read again 2026-12-14 (R389) | Through the fetch tool, whole | Page states none | Lines 26a to 26f sized `n × 4`, `n × 24`, `n × 12`, `n × 16`, `n × 6`, `n × 8`: each field's `n` values together, every set's count before any set's type. Nothing on which axis C0 lies on, the direction C turns, or the intensities' order beyond the size `(Mc2 − Mc1 + 1) × Ng × 6` |
| Autodesk AutoCAD 2023 help, "About IES Standard File Format" | Through the fetch tool, whole, 2026-12-14 (R389) | Autodesk's; nothing copied | Horizontal angle 0 "is oriented parallel to the length of the luminaire"; the values a horizontal angle at a time, vertical angles ascending. Nothing on the direction horizontal angles turn |
| schorsch.com, "Help – Online Converter for Luminaire Data Files" (lumconv) | Through the fetch tool, whole, 2026-12-14 (R389) | The site's; nothing copied | EULUMDAT's C0 plane lies along the luminaire's short axis and IESNA's along its long one; the converter turns every file onto the long axis. No angle or sign for the turn, nothing on the direction C turns |
| AGi32 help, "Photometric File Type C – Concepts" | Through the fetch tool, whole, 2026-12-14 (R389) | © Lighting Analysts | A road head's street side is 270° to 90°, its house side 90° to 270°, "this assumes counterclockwise rotation", with no viewpoint named. Nothing on which axis 0° lies on |
| Paul Bourke's pages on lighting file formats | Through the fetch tool, 2026-12-14 (R389) | — | No EULUMDAT layout on the page read; nothing taken |
| A Rust crate that reads both formats (`eulumdat`, docs.rs) | **Its licence read: AGPL-3.0-or-later**; its code **not read** | Excluded by [ADR-0014](../adr/0014-apache-2-license-and-dependency-policy.md) | Nothing taken; it is the crate R239 met |
| Filament, "Physically Based Rendering in Filament", §5.2.3 "Photometric lights" and §5.2.4 | Through the fetch tool, the part from character 100,000 to 200,000 | Page states none here | A profile is a **1D** texture of the mean over horizontal angles at each vertical angle, indexed by `acos(l·axis)/π`, **horizontal asymmetry dropped** ("most measured lights are … mostly symmetric"), normalised by its maximum, and as a mask scaled by the wanted intensity over the profile's integral (Monte Carlo over the sphere); punctual lights only. §5.2.4, area lights, is a placeholder |
| pbrt, fourth edition, §12.2.3 "Goniophotometric Diagram Lights" | Through the fetch tool, whole | Text CC BY-NC-ND 4.0 (footer read): **the idea cited, nothing copied** | A distribution as an image over an **equal-area** mapping of the sphere, looked up nearest-neighbour; its power the image's mean times 4π (every texel the same solid angle); colour from the light, the image one channel |
| Unity HDRP 17, "IES Profile" | Through the fetch tool, whole | Unity's copyright; nothing copied | A profile as a multiplying mask on point, spot **and rectangular area** lights; an importer makes a prefab at "the correct light intensity" |
| TxDOT Highway Illumination Manual, "Illumination Levels" and its table of design values | Through the fetch tool, whole (both pages) | No notice (a state agency's manual) | Illuminance (fc) or luminance (cd/m²) methods; the table "based on Table 3-5a from the AASHTO Roadway Lighting Design Guide" (not read), by road class and area type: Eavg, Emin, **Eavg/Emin**, Lavg, Lavg/Lmin, Lmax/Lmin and **Lv,max/Lavg** (0.3 on freeways and arterials, 0.4 on collectors, locals and alleys); the luminance method needs the pavement's reflectance (R1–R4, undefined there); a light loss factor on every calculation (0.65 for high-pressure sodium); cites ANSI/IES RP-8-14 |
| CIE 146/147:2002, the publisher's abstract | Through the fetch tool, whole | CIE copyright; nothing copied | The age-adjusted Stiles–Holladay disability glare equation holds for 1° < θ < 30°, a small-angle form to 0.1°, the general equation 0.1° to 100° with a pigmentation term |
| Stiles–Holladay's form `Lv = 10 E/θ²` (θ in degrees, E at the eye), and EN 13201-3's `TI = 65 Lv / Lav^0.8` (0.05 ≤ Lav ≤ 5 cd/m²) | **Secondary** (search snippets); a page reproducing a national adoption of EN 13201-3:2016 was found and **not used** (its standing as an authorised copy is not known); a maker's page (Leotek, read whole, no formula) says CIE 140:2019 corrected the TI calculation | — | Named, not taken: the current constants are in texts not read |
| Ryer, *Light Measurement Handbook* (International Light, 1997), "Basic Principles" | Through the fetch tool, whole | © International Light; nothing copied | The inverse square holds where the source "approximates a point"; **the five-times rule**: a distance over five times the source's largest dimension; at ten radii of a disc the error is 1% |
| Heitz and Hill's demo code, `ltc_quad.fs` and `ltc_disk.fs` in `selfshadow/ltc_code` | Through the fetch tool's account of each (the source text not seen; one line of the disk's quoted by the account) | BSD two-clause, as [the line light](line-light-grounding.md#what-was-read) read it; the files carry no header | **Rectangle**: the corners into the LTC's frame, then either **clipped to the horizon** (a 16-case switch on the corners' signs, 3 to 5 vertices) and the edges summed exactly with a rational fit of θ/sinθ, or **clipless**: the edges' vector form factor summed unclipped, its length and direction looked up in a table of a horizon-clipped sphere. **Disk**: an ellipse after the transform, its axes orthogonalised from a 2 × 2 eigen-problem, a cubic solved in closed form, the ellipse's form factor `L1·L2/√((1+L1²)(1+L2²))` (the account's quote), the horizon again from the sphere table. Diffuse is the same call with the identity. About four table fetches, two evaluations of 7 matrix products, 10 to 15 square roots and a cubic's trigonometry a light |
| Heitz, Dupuy, Hill and Neubelt 2016 (polygons) and Heitz and Hill 2017 (lines and disks) | The project page through the fetch tool for R333; **the papers not read** (PDF) | — | As R333 recorded: the clamped cosine under a 3 × 3 transform; no accuracy figures read |
| Lambert's polygon formula; Arvo's irradiance Jacobian (1994) and tensors (1995); Stark's vertex forms (2000) | **Secondary** (a search's account); the papers **not read** (PDF) | — | The irradiance of a uniform Lambertian polygon is a sum over its edges of the angle each subtends times the cosine of its plane's normal with the receiver's; vertex forms suit clipping, which yields vertices first |
| AGi32 help, "Luminous Box" | Through the fetch tool, whole | © Lighting Analysts | A source taken as a point when it is an area is not "discretized appropriately" near surfaces, the error largest close to them; its own subdivision not described |

## What a photometric file holds

**The web.** Both formats are a table of **luminous intensity (candela) over two angles** about
the luminaire: a **vertical angle γ from the nadir** (0° straight down, 180° straight up) and a
**horizontal angle C round the vertical axis** (the C-γ system: C0 is the luminaire's reference
direction, and the two formats do not put it on the same axis: below). LM-63 calls its planes
horizontal angles and its photometric type C the same system; types A and B (a horizontal or a
tilted polar axis, for floodlights) exist and are not read here. **A lamp with a web is a point
light whose intensity is the table's at the direction to the receiver**: everything the resolve
does with a point lamp (falloff, shadow ray, cap, faint test, grid) stays, and the cone's term is
replaced by a lookup.

**Where C0 lies.** LM-63's horizontal 0° lies along the luminaire's length (Autodesk's help);
EULUMDAT's C0 plane along its short axis, LM-63's along its long one (the lumconv help, which turns
every file onto the long axis). For a road head, whose length reaches from the pole over the road,
LM-63's C0 is across the road — AGi32 puts the street side at 270° to 90°, centred on 0° — and
EULUMDAT's along it. So the engine keeps one meaning: a lamp's `c0_axis` is the luminaire's length,
LM-63's C0, and an EULUMDAT web is read a quarter turn on, its C90 onto C0 (as R389 built it,
2026-12-14: [assets](../subsystems/assets.md#photometric-webs)). Which end of the length LM-63's C0
is, no page read says; for EULUMDAT's `Isym` 0 and 3 that end turns the luminaire's front to its
back, and those files are refused by name until a definition settles it.

**Which way C turns.** No page read states it: AGi32's "this assumes counterclockwise rotation"
names no viewpoint, and a lecture found in a search's summary (not opened) says LM-35's figures draw
it both ways. Searched again on 2026-12-15 (R389's build): CIE's vocabulary entry for the (C, γ)
system (ILV 17-25-090, read whole through the fetch tool) defines the half-planes and γ and names
no direction, pointing to CIE 121 (not read); LM-63-2002's own text was not reached (the ANSI
preview refused the fetch), and a public issue tracker's quotation of it, "measured counterclockwise
in a horizontal plane" with no viewpoint, is secondary and taken as no more than AGi32's line. So
the question stays open. The engine's convention is C90 = C0 × nadir, counter-clockwise seen from
behind the luminaire looking along its nadir; the image, the CPU reference and the shader hold it alike, and the
first maker's asymmetric file read against its own polar plot confirms it or turns it.

**Units.** LM-63's values are candela times the multiplier (and the ballast factor, which a maker
sets to scale a measured lamp to a ballast's), for the rated lamp lumens the file names, or
**absolute** where the lumens are −1 (an LED head measured whole). EULUMDAT's are **cd per 1,000
lm** of the lamp set's flux times the conversion factor, absolute where the lamp count is negative.
So both reduce to candela by one product read from the file, and the engine's lamp keeps its unit:
candela with a sky (into the frame's units by `k_sky_sun_lux`, as today), the stand-in's units
without one.

**Symmetry.** A file stores the planes its symmetry needs and a reader unfolds them: LM-63's last
horizontal angle 0 (one plane, axial), 90 (a quadrant, mirrored to four), 180 (half, mirrored
about C0–C180), 360 (all); EULUMDAT's `Isym` 1 to 4 likewise, with plane C0–C180 or C90–C270 or
both. **Which EULUMDAT planes each `Isym` stores (the indices `Mc1` to `Mc2`) was not read**: the
reader writes its unfolding from the symmetry's definition, and a case holds a file of each `Isym`
against the same distribution written whole (`Isym` 0). A road head is usually mirrored about the
plane across the road (C90–C270 in a file whose C0 is along it), so half the planes are stored.

**Between the angles.** No source read says how to interpolate, and the standards were not read.
**The choice here is piecewise-linear in γ and in C on the file's own grid** (C wrapping at 360),
because it reproduces every measured node exactly, never goes negative, never passes the larger of
its neighbours, and keeps a cut-off's edge where the file puts it — a cubic overshoots at a sharp
cut-off and can ring below zero above it. Uneven spacing is allowed by both formats and costs a
search a lookup, so **the web is resampled once at the load** onto an even grid (below), the
resampling itself linear in the file's angles (additions, products and one division: no C library
call decides a byte, so the same file gives the same texels on every toolchain, as the content
build's rule asks).

**The opening.** Both formats name the **luminous opening's size** (LM-63: width, length, height,
with sign conventions for round shapes read only secondarily; EULUMDAT: length or diameter, width
or 0 for round, and four heights). **A web is a far-field measurement**: by the five-times rule a
goniophotometer stands more than five of the opening's largest dimensions away, so the table is the
light of a point at the opening's centre as seen from there, and says nothing about the light a
metre from a 1.2 m troffer. The opening is therefore what joins the two halves of this page: inside
a few of its dimensions, a fixture is a shape (below); beyond them, a point with its web.

**Licences.** The **formats** are data layouts: LM-63's text is an ANSI/IES standard sold by the
IES, and a reader implemented from a description of the layout takes no text of it; EULUMDAT has
no licence and no standing beyond Stockmar's published proposal; renderers read both (Unity's
importer, read above). **A file** is a maker's, under the maker's terms — each fixture's file is a
question for whoever ships it, never for the engine. So **no maker's file enters the tree**: the
reader's cases write their own small files (a table this page or the case defines, in a scratch
directory), and a scene that names a maker's file names a path outside the repository, as a
sample's assets are.

## What a road asks, and what the engine can check

**The quantities.** Road lighting is specified either by **illuminance** on the road (lux;
Eavg, Emin, the uniformity **Eavg/Emin**) or by **luminance** of the road toward a driver (cd/m²;
Lavg, Lavg/Lmin, Lmax/Lmin), with a limit on **disability glare** (RP-8's veiling luminance ratio
Lv,max/Lavg; EN 13201's threshold increment TI), all maintained values (a light loss factor
applied). [Many lamps](many-lamps-grounding.md#street-lighting-and-the-reach-the-engines-exposure-gives)
has EN 13201-2's classes (M1–M6 by road luminance 2.0 to 0.3 cd/m²; P1–P6 by illuminance 15 to 2
lux; C classes 50 to 7.5 lux), secondarily. **The North American table** (TxDOT's, from AASHTO's;
converted here at 10.764 lux a footcandle):

| Road, area | Eavg | Eavg/Emin | Lavg | Lv,max/Lavg |
|---|---|---|---|---|
| Principal arterial, commercial / intermediate / residential | 17.2 / 12.9 / 8.6 lux | 3 | 1.2 / 0.9 / 0.6 cd/m² | 0.3 |
| Minor arterial | 15.1 / 10.8 / 7.5 lux | 4 | 1.2 / 0.9 / 0.6 | 0.3 |
| Collector | 11.8 / 8.6 / 6.5 lux | 4 | 0.8 / 0.6 / 0.4 | 0.4 |
| Local | 8.6 / 7.5 / 4.3 lux | 6 | 0.6 / 0.5 / 0.3 | 0.4 |

G-T26's "12 to 17 lux" is the principal arterial's intermediate to commercial span.

**What the engine can check, and what it cannot.** *Illuminance* is a function of the lamps and
the geometry alone, so it can be checked exactly: on a Lambertian road of albedo ρ the radiance is
`ρE/π`, and the capture's linear encoding is that radiance under the frame's exposure (renderer.md:
1.0 a white Lambertian surface under the metered light), so **a linear capture of a road of known
albedo, at a known exposure, is an illuminance meter**, and a CPU meter summing the reference's
lamps over a grid is its truth. *Luminance* needs
the road's reflection as the standards define it — CIE's tabulated r-tables, RP-8's pavement
classes R1 to R4 — which were **not read** and which the engine's GGX asphalt is not fitted to; so
the luminance criteria are **not** checked by this design (a fitted road material is a later
question, [below](#choices-left-to-the-owner)). *Glare* needs the illuminance at a driver's eye
from each head and the angle to it; the engine can compute both on the CPU from the webs, but the
current constants (CIE 140:2019, EN 13201-3:2016) were not read, so a TI is not reported.

**What a head must give, by arithmetic.** A road's mean illuminance is the flux that lands on it
over its area: `Eavg = U Φ / (S W)`, with Φ the lamp's flux, S the spacing, W the width and U the
share landing on the road (the utilisation; an assumption below, not a source's). Poles every 35 m
on one side of a 15 m road (an assumption) light 525 m² each, so **12.9 lux asks 6,770 lm on the
road a head**: with a 16,000 lm head (the Toronto session's), a utilisation of 0.42. A round cone
spends its flux on a disc round the pole, the half of it over the kerb and the facades; a head
whose peak is thrown along the road puts it between the poles. **Where the cone falls short is
directional, not total**, which is what a web carries and a cone cannot.

## The near field of a rectangle and a disc

**A uniform Lambertian emitter of luminance L.** A screen, a lit window, a troffer's diffuser, an
LED panel: each point emits L every way into its front half-space. Seen from a receiver, its
illuminance is `E = ∫ L cos θ_r dω` over the solid angle it fills (θ_r from the receiver's
normal), so **E can never pass πL**, the whole hemisphere filled. A point of the same far-field
intensity `I = L A cos θ_e` (A the area, θ_e from the emitter's normal) gives `E = I cos θ_r /
d²`, which grows without bound as d falls: the hot spot.

**The closed forms, derived here** (by hand; the night's reference checks each by quadrature):
- **A disc of radius R, the receiver on its axis and facing it, at a distance h**: the disc fills a
  cone of half-angle α, `sin²α = R²/(R² + h²)`, and `E = πL sin²α = πL R²/(R² + h²)`. The point
  law gives `πL R²/h²`, so **their ratio is `h²/(R² + h²)`: 0.990 at ten radii** (five diameters,
  Ryer's 1%) and 0.996 at sixteen.
- **A rectangle in a plane parallel to the receiver's, one corner straight over it**, sides a and
  b at a height h, `A = a/h`, `B = b/h`: `E = (L/2) [A/√(1+A²) · atan(B/√(1+A²)) + B/√(1+B²) ·
  atan(A/√(1+B²))]`, the configuration factor of the corner's rectangle times πL. **Checked here
  in two limits**: a quadrant of an infinite plane (A = B → ∞) gives πL/4, a quarter of the
  hemisphere; a small rectangle (A, B → 0) gives `L ab/h²`, the point law. Any rectangle in a
  parallel plane is four such corners with signs.
- **A square of side s on the axis**, by four corners with `x = s/2h` and `u = x/√(1+x²)`: `E = 4L
  u atan u`, and against the point law `u atan u / x² ≈ 1 − 4x²/3`: **0.987 at five sides, 0.997
  at eight diagonals**.
- **A sphere** fully above the receiver's horizon gives `πL R²/d²` exactly at any distance, which
  is why R86's globe can be a point: only a flat source needs a shape.

**The hot spot, sized.** A screen of 2 m × 1 m at 400 cd/m² (the luminance an assumption; a
Lambertian screen another, since an LCD is not one) on axis in front of a wall, facing it: as a
point (I = 800 cd) it gives 32 lux at 5 m, 3,200 lux at 0.5 m and 20,000 at 0.2 m; as a rectangle
**31.0, 841 and 1,145 lux** (the bound πL is 1,257): the point is 3% high at 5 m, 3.8 times at
0.5 m and 17 times at 0.2 m. That is G-T26's hot spot, and it is the whole near-field error: past
eight of the source's largest dimensions the two agree to under half a percent.

**The real-time forms.**
- **Rectangle, diffuse: exact.** Lambert's edge sum over the rectangle clipped to the receiver's
  horizon (3 to 5 vertices): an angle, a cross product and a normalise an edge. Exact for a
  uniform emitter, so the diffuse term has no approximation to measure; the cost is the clip.
- **Rectangle, specular: LTC on the polygon** (Heitz et al. 2016): the same edge sum over the
  corners transformed by the inverse of the lobe's matrix, the table's two fetches shared by the
  pixel and by every LTC light there — **the table R333 fits to the engine's BSDF**, so a rectangle
  adds no table of its own. Clipped, it is the exact integral of the fitted lobe; **clipless** (the
  edges' vector form factor unclipped and a table of a horizon-clipped sphere) saves the 16-case
  clip at an error where the polygon straddles the horizon, which nobody here has measured.
- **Disc: LTC on the ellipse** (Heitz and Hill 2017; the demo's account above): no edges and no
  clip, a cubic solved in closed form and the ellipse's form factor, the horizon from the same
  sphere table. With the identity matrix it is the diffuse term, exact while the disc is wholly
  above the horizon and the table's approximation when it is not.
- **The representative point** (Karis 2013, known here only as R333 recorded it): one direction to
  the shape's most important point and a widened lobe. A rectangle's highlight in a polished floor
  is a rectangle, which one point cannot draw; recommended against for the same reasons as for the
  tube.

**Shadows.** One ray to the centre makes a hard shadow of a 2 m screen. As for the tube, the shape
is split into **K parts of its own** — a rectangle into 2 × 2 sub-rectangles, whose closed forms
**add exactly to the whole's** (Lambert's sum and the LTC integral are both additive over a
partition), a ray to each part's centre — and `L = Σ vₖ partₖ`. **With every ray agreeing (seen or
blocked), the sum is the whole's integral times 1 or 0**, so a pixel evaluates the parts only where
its rays disagree: the penumbra pays four integrals, everything else one. A disc's parts are not
discs: its four quadrants' rays weight the whole disc's integral by each quadrant's share of the
point-law light (an approximation, measured against the path tracer, R346). K is 4 for both, the
cap's eight rays a pixel holding two shapes; past eight dimensions, one ray.

## A fixture with a web and an opening

**The far field is the web.** A point at the opening's centre with the table's intensity toward the
receiver is the measurement itself, exact as far as the file is, past five dimensions by the rule
and past eight within half a percent of the near-field form (above).

**The near field, from the web.** A flat opening that shows the same luminance from each of its
points in a direction has `I(ω) = L(ω) A cos θ_e(ω)`, so the web gives a luminance a direction,
`L(ω) = I(ω)/(A cos θ_e)`. Taking **each part's luminance at the direction from its centre** and
its closed form as a uniform emitter's makes the parts' sum converge to the web's point law as the
receiver recedes, and to a bounded, shaped light as it approaches: a road head's lens 0.5 m wide
lights the pole beside it as an area, the road beneath as its web. **Where it fails**: within a
dimension of the opening its directions span the web's gradient, which one luminance a part
flattens (the four parts halve that span); and toward the opening's own plane `cos θ_e → 0`, where a
measured web must fall to zero with it — a file that does not (a lens that glows sideways) is
clamped there, and a case shows the clamp's effect. An opening with depth (EULUMDAT's heights; a
drop lens) is taken as its face; a box is a later question.

## The engine's side

**Where it enters the lamp.** `engine.scene.Lamp` (version 2 when this was written; R389 made it 3,
with `profile`, `c0_axis` and `flux_lm`, so R333's tube takes the next): the next version, additive,
gains **`profile`** (a path to a `.ies` or `.ldt` beside the scene's
file; a lamp with none is what it was, to the byte), **`c0_axis`** (the luminaire's length, LM-63's
C0: "Where C0 lies", above; any length; `direction` becomes the web's nadir, γ = 0), and **`opening`** (absent: a
point; `{ "rect": [length_m, width_m] }` with its length along `c0_axis`; `{ "disc": diameter_m }`).
With a profile, `intensity` is refused and **`flux_lm`** may scale the web to a flux (the web's own
candela otherwise); a profile with a cone is refused (the web is the cone), as is a `c0_axis` not
perpendicular to `direction` within a tolerance (it is then made so in f64). A shape without a
profile takes `luminance` (cd/m², the screen's) or `flux_lm` (a Lambertian face's flux is πLA). A
prop's lamp turns all three axes with the instance as R239 turns `direction`. **The opening the
file names is checked against the lamp's, not used**: the shape is the scene's, and a difference
past a tolerance is a warning naming both.

**`gfx::ResolveLight` does not grow** (64 bytes). `spot.w` is free today (the header says so), and
becomes **the web's index plus one** (its bits; 0: none). A point or spot lamp with a web keeps its
nadir in `direction_type.xyz` and puts its C0 axis, octahedrally encoded, in `spot.xy`, which the
cone left (a web has no cone), its globe in `spot.z`. A **rectangle** (`k_light_rect`) puts its
centre and reach in `position_radius`, a half-extent along C0 in `direction_type.xyz`, the other
half-extent in `spot.xyz` (the normal their cross product; it emits to the normal's side), the web
in `spot.w`; a **disc** (`k_light_disc`) its normal scaled by its radius in `direction_type.xyz`,
its C0 in `spot.xy`. Both types come after R333's `k_light_line`, so the **six threshold tests of a
light's type** that R333 found (`w >= 1.5` for directional in five readers, `w >= 0.5` for a spot
in `light_sample`) must already be equalities, which R333's stage makes; if this row lands first,
it makes them.

**Where the resolve reads it.** A **web** is read inside `light_sample`, where the cone's term is
read today — the angle from the nadir by one `acos`, the horizontal angle by one `atan2` in the
nadir's frame, one bilinear fetch — so **the cap's ranking, the faint test, the shadow ray, the
traced hits' walk (R347) and the reference path tracer's `light_sample` all follow it at no cost of
their own**. A **shape** takes a branch before `light_sample`, as R333's tube does: its parts, its
closed forms, its rays; past eight of its largest dimensions from the point it falls back to the
point-with-web form, so a far shape costs a point. The ranking's weight for a shape is its
unshadowed irradiance (the diffuse closed form, no eye in it), as R333's is.

**The light grid**, which R353 changes from a bit a light to a list of indices tonight (read on
[many lamps](many-lamps-grounding.md#the-stages), not in code): a web leaves the sphere as it is (the
reach bounds the light whatever the table says); a shape is entered as **the sphere of its reach
plus its half-diagonal** about its centre, its window taken on the distance to the shape's nearest
point, zero outside that sphere — so neither form of the grid's builder changes, and a tighter box
is a later refinement against whichever form `main` then has.

**As R389 wrote it (2026-12-14, not yet compiled or run), the C0 axis is not in `spot.xy`**: it
travels as its angle round the nadir, 16 bits in `spot.w`'s high half beside the image's slot in
the low half (`gfx::web_light_word`), so `spot.xy` keeps a cone that bounds the web, which a
pipeline made without the web's constant reads; [renderer](../subsystems/renderer.md#a-lamps-photometric-web)
has why. **And two departures from the paragraph below**:
the γ axis has **129 rows**, so that every step is exact in binary and 90° and both poles are
rows — a full cut-off's horizontal a node rather than a blend of the light below it and the dark
above — and the image is **filtered by hand**, four texel loads and f32 weights, so a node is read
exactly and no sampler's few bits of fraction move an edge; the texels are R32 floats holding the
halves' values (66,048 bytes a fixture, the halves 33,024). [assets](../subsystems/assets.md#photometric-webs) and
[renderer](../subsystems/renderer.md#a-lamps-photometric-web) have the rest.

**The web's image.** Resampled at the load into **128 × 128 halves, γ from 0 to 180° and C from 0
to 360°** (1.4° and 2.8° a texel, finer than the files' usual 2.5° to 10° steps), normalised by the
web's maximum with the maximum folded into the light's intensity, **32 KiB a fixture**, a bindless
sampled image a fixture (the material set's, which `clamp_bindless` already sizes); a city's few
dozen fixtures are about a megabyte, and the bindless slots they take are counted against the
material set's room. **Hardware bilinear filtering** weighs with a few bits of fraction (eight on
the cards here, four allowed), which moves a cut-off's edge by at most a step of 1/256 of the
texel's difference; the reference mirrors the table and filters in double, and the case's
allowance (R86's 2% and 0.002) covers it — or the shader filters by hand with four fetches,
measured if it does not.

**What a scene with no fixture pays: nothing.** The web's lookup and the shape's branch sit behind
a specialization bit the load sets only where the scene's file or a prop names a profile or an
opening, as the cap's `k_spec_scene_light_cap` is set: a scene with neither compiles the resolve it
compiles today, its pipelines' statistics word for word, makes no image and hands the resolve the
same array. Its bit is taken from the word when the stage is built (the word's bits are not
allocated by a page).

**The content build's part.** A web is kilobytes of text and its resample is microseconds, so
**it is parsed at the load**, in `domain/assets` beside the glTF reader (CPU only, no GPU; the
image's upload is the renderer's), with no derived-data entry, no container section and no cache
version moved. A derived `.web` keyed by the file's bytes is the later form if a scene of hundreds
of fixtures ever loads slowly; the parse's determinism stance (no C-library call decides a byte)
makes either the same bytes.

**LOD by distance.** A web costs a fetch at any distance, and a far head's pool is what a street is
seen by, so the web has no LOD of its own. A shape's is the fallback above: **past eight of its
largest dimensions it is its web's point** (one ray, no parts), a test of the point against the
light's position, the same for every frame, so nothing flickers; the seam it leaves is under half
a percent of the light (derived above for a disc and a square), held by a case at the boundary
rather than assumed. Lamps past the frame's room are R249's, not this row's.

## What each costs a light and a pixel (estimates; nothing measured)

The baseline is R86's (renderer.md, "Lamps"): a point lamp reaching every pixel of a 3840 × 2160
frame costs about **0.022 ms of shading and 0.043 ms of shadow ray** under traced shadows, **2.7 ps
and 5.2 ps a pixel** — upper bounds, flown on a machine that was not quiet.

| | A point lamp (R86) | A point or spot with a web (R389) | A rectangle (R390) | A disc (R390) |
|---|---|---|---|---|
| Shading, a light | 2.7 ps a pixel | **+0.3 to 0.6 of a point's** (an `acos`, an `atan2`, a frame, one bilinear fetch): 3.5 to 4.3 ps | the diffuse clip and edge sum, the LTC sum over the transformed corners (the table's fetches shared): **4 to 8 times a point's** where it reaches, 11 to 22 ps; a penumbra pixel up to 4 times that again | two LTC ellipse evaluations (a cubic each), the sphere table: **4 to 7 times a point's** |
| Rays | 1 | 1 | K = 4 within eight dimensions, 1 beyond | the same |
| Registers | — | a handful (the frame and the fetch) | **20 to 30 more at its peak**, as R333 estimated the tube's; folded out where the bit is 0 | the same |
| Memory | 64 bytes a light | the same; **32 KiB a fixture's web** (64 KiB as R389 built it: R32 texels of the halves' values, since the RHI names no 16-bit single-channel format) | the same 64 bytes; R333's 64 KiB table, shared | the same |
| The grid's CPU | one sphere | unchanged | one sphere, grown by the half-diagonal | the same |
| A scene with none | — | nothing: the bit is 0 | nothing | nothing |

So **a street of webbed heads costs what its spots cost plus a third to a half of their shading**
(a tenth to a fifth of each light's whole, since the ray dominates), and the near-field shapes
cost what R333's tube costs where they are near and a point where they are not. What would measure
each: the resolve's median on a fixture of webs and of shapes at 4K, interleaved with `main`'s
binary, the watts beside it; `ENGINE_PIPELINE_STATISTICS=1` for the registers; the frame record's
`light_cap_pixels` for the rays.

## What the cases measured

R389's cases (`systems/renderer/tests/lamp_web_tests.cpp`), on the RTX 5090 in msvc-debug on
2026-12-16, the lock shared with two other agents' runs, so the seconds are not costs:

| Case | Measured |
|---|---|
| The reference's lopsided head, 60 degrees out | 0.8649 of the peak on its raised side (+x), 0.2666 on the other three: 3.24 times |
| The floor under traced shadows | 3,306 pixels held to the reference (1,432 on the raised side), the worst at 0.120 of R86's allowance |
| The floor under the cascaded maps | the same 3,306 and 1,432, the worst at 0.120 |
| The street, its middle span under the web | average 11.4697 against the CPU meter's 11.4739 (0.04 %); average over least 3.1705 against 3.1704 |
| The street under R239's 70-degree cone at the same peak | average 7.8266; average over least 160.3 |

The same cases ran at the merge on the gate's weaker card (no ray queries): the floor under the
cascaded maps green, the cases that trace skipped.

**The cost, flown 2026-12-16** from batch 96's gated release binary: lantern-street with a synthetic
head's web on every lamp (503 lm each, the 40 cd point lamp's own flux) against the same street with
none, 3840 × 2160, `--raster rt --shadows rt`, along its camera path, plain, webbed, webbed, plain,
1,800 frames each, the machine in use (16 to 61 % of the CPU others'):

| Median, ms | plain | webbed | webbed | plain | web |
|---|---|---|---|---|---|
| Resolve | 0.594 | 0.640 | 0.637 | 0.595 | **+0.044** |
| The resolve's rays (`trace`) | 0.359 | 0.359 | 0.359 | 0.359 | 0.000 |
| Frame | 1.067 | 1.113 | 1.109 | 1.067 | **+0.044** |

So a street whose every lamp has a web pays 7 % of its resolve, nothing on its rays, inside the
estimate above. A scene that names no profile drew the same PNG bytes from the binary before R389
and this one (lantern-street at 1920 × 1080, the elder grove at 3840 × 2160, each from its default
camera, which stands far back).

**What the look showed.** The heads throw down and along the street and the walls' tops go dark above
the lamp, as a downlight's should. On a wall close in front of a lamp a thin vertical crease stands
where the web has its least: the synthetic table has a row every 15° of C and the lookup is linear
between rows, so a smooth minimum is drawn as a corner. A maker's file with rows as coarse will show
the same one; a smoother interpolation over C at the resample, which costs a pixel nothing, is R389's
to weigh against reading the maker's table as the standard's linear one.

## The stages

- **R389 — a lamp's photometric web.** The reader of LM-63 (1995 to 2019 headers; TILT=NONE, and
  INCLUDE refused by name until a fixture needs it) and EULUMDAT (every `Isym`), absolute and
  relative photometry, in `domain/assets`; the lamp's `profile`, `c0_axis` and `flux_lm`; the
  resample; the web's image and `spot.w`; `light_sample`'s lookup; `brdf_reference.h`'s mirror.
  **What it proves**: a file of each symmetry unfolds to the same web as the whole table; a web
  read twice is the same bytes on every toolchain; a webbed lamp's light on the floor rig is the
  reference's within R86's allowance under traced shadows and the maps; an axially symmetric web
  tabled from R239's cone draws the cone's picture within that allowance; a scene with no profile draws `main`'s bytes and
  compiles its pipelines; and **a road**: a straight street of poles 35 m apart with a synthetic
  head whose peak is thrown along the street (a table the case defines, not a maker's), measured on
  a white road from the linear capture at the standard's quantities (Eavg, Emin, Eavg/Emin) against
  the CPU meter within 2%, and the same street with R239's cone beside it, so the page states what
  the web bought.
- **R390 — rectangle and disc lamps.** The lamp's `opening`, its luminance or flux; `k_light_rect`
  and `k_light_disc`; the exact diffuse and the LTC specular (on R333's table, or the
  representative point if the owner chose it there); the parts and their rays; the grid's grown
  sphere; the fallback past eight dimensions; a web on a shape by its parts' luminance; the
  reference in double (the closed forms and a quadrature of the engine's BSDF over the shape).
  **What it proves**: the closed forms against the quadrature (the disc on its axis to 1e-9, the
  corner form in both limits, the parts summing to the whole); the floor rig's light from a 2 × 1 m
  rectangle at 0.2, 0.5 and 5 m held to the reference, never past πL; the seam at eight dimensions
  under half a percent; a shadow's penumbra in five levels against R346's path tracer where it
  exists; a scene with no shape the bytes of `main`.

R389 depends on nothing; R390 on R333's stage 1 (the type equalities and the table) or makes both
itself. Neither waits on R353, whose grid form they leave alone.

## Choices left to the owner

- **Whether a shape carries a web, and how.** Recommended: yes, a part's luminance from the web at
  its centre's direction (above): the same fixture is right on the road and on the pole. The
  alternative, a shape always Lambertian and a web only on a point, is simpler and wrong for a road
  head near anything.
- **The shape's specular form.** Recommended: whatever R333 settles for the tube, so one table
  serves both; LTC if the table is built.
- **Real fixtures' files.** Recommended: none in the repository; a scene names a maker's file by a
  path outside it, the scene's author answering for its terms, and the engine's cases synthesise
  their own tables.
- **The fallback's distance.** Recommended: eight of the largest dimensions (a seam under half a
  percent, about one 8-bit code at a display's white), not the rule's five (a percent and more).
- **A road material fitted to the standards' r-tables**, so the luminance criteria can be checked
  too. Recommended: not now; the illuminance criteria check the lamps, which is what this row
  changes, and an r-table is a material's row.
- **The disc's shadow**: quadrant rays weighting the whole (recommended, and measured), or the disc
  shaded as its inscribed parts' polygons (exact parts, more shading).

**The owner's answers (2026-12-14).** A shape carries its fixture's web: yes. The specular form: linearly transformed cosines. Real fixtures' files: none in the repository. The fallback's distance: eight to start, as a tunable, judged by the picture, since "it may be resolution dependent". A road material fitted to the r-tables: "not yet, but we will need to when we're ready for it" (roadmap R401). The disc's shadow: quadrant rays.
