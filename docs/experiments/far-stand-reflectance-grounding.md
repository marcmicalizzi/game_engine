# A far stand's light without rays: the grounding and the measurement (R412)

Roadmap R412 (2026-12-18, batch 99; [ADR-0059](../adr/0059-the-far-forest-is-the-renderers-per-world-tile.md),
[renderer](../subsystems/renderer.md#the-far-forest)). **Grounded and designed, nothing flown**: the
sources below were read on the day; nothing was compiled, run or measured; everything said of the
engine was found by reading its source at `dbefd9103` ("read, not run"). The flight and its
reducer are written as text outside the repository (below, "The flight's files") for a builder of
another night.

The row's question: ADR-0059 meant the far forest to be untraced and in no cascade; on that day a
far stand's trees stop shading each other and the ground between them, while the trees inside the
ring keep their traced shadows, and nothing holds a stand's mean brightness the same across the
hand-off. The owner pointed at Bruneton and Neyret 2012, whose far model is a forest's reflectance
as remote sensing writes it: a pixel holds sunlit ground, shadowed ground, sunlit crown and
shadowed crown, in shares that follow from the view, the sun, the slope and the stand.

**One finding first, by reading**: ADR-0059's blocker is gone. Its decision 4 kept the far forest
traced because `GpuScene::place_instances` rewrote a moved instance's flags; since 2026-10-31 it
keeps every bit but the uniform-scale one (`gpu_scene.cpp`, `place_instances`: `kept = entry.flags &
~k_instance_uniform_scale`, the comment naming R111 as what found it). The bits an untraced far
forest needs exist (`gfx::k_instance_untraced`, bit 6, R110: drawn, out of every light's ray mask;
the cascade bits 2 to 4), and the far tiles simply carry none: a far tile's mesh has no generator
section, so `mesh_caster_policy` gives it 0 and it is traced and cascaded as any rigid instance.
The renderer page's "Untraced was the intent, and is not possible today" was stale on that point
(mended since; R412 part 1, 2026-12-20, makes the write a setting).
What an untraced far forest still lacks is one write and a decision. The write: nothing sets a far
tile's bits today (its `SourceMesh` has no species, `far_forest.cpp`'s `make_source`, so
`mesh_caster_policy` gives 0), so the switch ORs them into the far tiles' instances beside
`mesh_policy_` in `GpuScene::create`, found by `FarForestData::tiles[].instance` and never by a
mesh's name. The decision: which bits they take, and what lights them instead, which is this page.
ADR-0059 is Proposed, and its first "Revisit when" line (`place_instances` keeps the policy bits)
has been met since 2026-10-31: when the switch's default changes, its decision 4 is updated there
while it is Proposed, or superseded by a new ADR if it has been accepted by then.

## The sources, and how far each was read

| Source | Read | How to find it |
|---|---|---|
| Bruneton, E. and Neyret, F., *Real-time Realistic Rendering and Lighting of Forests*, Computer Graphics Forum 31(2pt1), 373–382, 2012 | **in full**, the owner's copy as extracted text (some symbols lost in the extraction) | doi 10.1111/j.1467-8659.2012.03016.x; HAL hal-00650120 |
| Wanner, W., Strahler, A. H. et al., *Global retrieval of bidirectional reflectance and albedo over land from EOS MODIS and MISR data: theory and algorithm*, J. Geophys. Res. 102(D14), 17143–17161, 1997 | **in full** as text (UCL Discovery's copy, item 1337845); its equations came through garbled | doi 10.1029/96JD03295 |
| Lucht, W., Schaaf, C. B. and Strahler, A. H., *An algorithm for the retrieval of albedo from space using semiempirical BRDF models*, IEEE TGRS 38(2), 977–998, 2000 | **text in full**; its equations (39)–(44), the LiSparse-R kernel, are images the text extraction does not carry | doi 10.1109/36.841980 |
| Jiao, Z., Schaaf, C. B. et al. (with Li, X. and Strahler, A. H.), *A method for improving hotspot directional signatures in BRDF models used for MODIS*, *Remote Sensing of Environment*, 2016 (the year and journal as a search index gives them; volume and pages to be checked before a C₁ or C₂ is pinned) | **in full**, the author manuscript on NASA NTRS | NTRS 20170002736 |
| Strahler, A. H., *Geometric-optical modeling of a conifer forest canopy* (progress report, Hunter College) | **in full** (three pages) | NTRS 19860004330, the work published as Li and Strahler 1985 |
| Li, X. and Strahler, A. H., *Geometric-optical modeling of a conifer forest canopy*, IEEE TGRS GE-23(5), 705–721, 1985 | **not reached** (no open copy); only the report above | doi 10.1109/TGRS.1985.289389 |
| Li, X. and Strahler, A. H., *Geometric-optical bidirectional reflectance modeling of a conifer forest canopy*, IEEE TGRS GE-24(6), 906–919, 1986 | **abstract only**, as an index reports it | doi 10.1109/TGRS.1986.289706 |
| Li, X. and Strahler, A. H., *Geometric-optical bidirectional reflectance modeling of the discrete crown vegetation canopy: effect of crown shape and mutual shadowing*, IEEE TGRS 30(2), 276–292, 1992 | **abstract only**, as an index reports it | IEEE Xplore, by its title and issue |
| Schaaf, C. B., Li, X. and Strahler, A. H., *Topographic effects on bidirectional and hemispherical reflectances calculated with a geometric-optical canopy model*, IEEE TGRS 32(6), 1186–1193, 1994 | **abstract only**, as an index reports it | doi 10.1109/36.338367 |
| Strahler, A. H. and Jupp, D. L. B., *Modeling bidirectional reflectance of forests and woodlands using Boolean models and geometric optics*, Remote Sensing of Environment 34(3), 153–166, 1990 | **not reached**: a bibliographic record only (some cite it as 1991) | the journal, by its volume and pages |
| Wanner, W., Li, X. and Strahler, A. H., *On the derivation of kernels for kernel-driven models of bidirectional reflectance*, J. Geophys. Res. 100(D10), 21077–21089, 1995 | **not reached** (the kernels' own derivation) | doi 10.1029/95JD02371 |
| Chen, J. M. and Leblanc, S. G., *A four-scale bidirectional reflectance model based on canopy architecture*, IEEE TGRS 35(5), 1316–1337, 1997 | **abstract only**, as an index reports it | doi 10.1109/36.628798 |
| The MODIS BRDF/albedo ATBD (Strahler, Muller et al., version 5.0, 1999) | **not reached**: both hosts refused on the day (a refused connection and a 503) | LP DAAC, MCD43_ATBD.pdf |

So the equations below are the published model as the sources I could read state it in words and as
Bruneton and Neyret write it in their own notation; where a formula was read in neither (the
overlap's closed form, the dense kernel), it is written in its standard published form and marked,
to be checked against Wanner et al. 1995 or the ATBD before a number is pinned.

**Numbers taken from a paper by this page's writer and not yet checked a second time** (the page's
reader could reach neither text: HAL and the publisher refused Bruneton and Neyret, and Jiao et
al.'s manuscript would not extract): from Bruneton and Neyret, the tables' 131 kB, the hotspot
term's a₁ = 0.2 and a₂ = 20, the switch where a tree is about 3 pixels, and the shade's 0.6 ms of a
30 ms frame; from Jiao et al., C₁ from 0.3 to 1.2, C₂ from 1° to 6°, the optimum of 0.4 and 4.5°,
and Bréon et al. 2002's 1° to 2°. They stay as read, marked † where they stand below; none is
pinned until a second reading confirms it. Bréon et al. 2002, Chen and Cihlar 1997 and Liang and
Strahler 1993 are not in the table above: their numbers are second-hand, through Jiao et al. and
Bruneton and Neyret.

## The geometric-optical model

**The scene** (Strahler and Jupp 1990, Li and Strahler 1992, as Bruneton and Neyret and Lucht et al.
state them). Crowns are opaque spheroids on stems of no width, their centres a Poisson field on the
ground. A pixel holding many of them is the sum of four parts, each of one radiance:

L = k_g L_g + k_ḡ L_ḡ + k_t L_t + k_t̄ L_t̄,  k_g + k_ḡ + k_t + k_t̄ = 1

| Symbol | Meaning | Range |
|---|---|---|
| r | a crown's horizontal radius, metres | from the species; a stand's mean square E[r²] enters |
| b | a crown's vertical half-axis, metres | b/r = 1 for the MODIS sparse kernel (round crowns), 2.5 for the dense one (prolate), Wanner et al. 1997 table 2 |
| h | the height of a crown's centre above the ground, metres | h/b = 2 in both MODIS kernels (Wanner 1997; Lucht 2000: spheres raised by half their diameter) |
| λ | crowns per square metre of ground | any; the model is exact for Poisson centres at every density, its kernels are approximations |
| m = λπE[r²] | the crowns' projected area per ground area seen from overhead; 1 − e^(−m) is the cover | 0 to about 3 (cover 0 to 95 %) |
| θ_i, θ_v | the sun's and the view's zenith angles | 0 to 90°, the kernels used to about 70–80° |
| φ | the azimuth between the sun and the view, 0 when both are on one side | 0 to 180°; θ_i = θ_v, φ = 0 is the hotspot |
| θ′ = arctan((b/r) tan θ) | the equivalent-sphere zenith: the same shares as spheres of radius r | — |
| k_g, k_ḡ, k_t, k_t̄ | sunlit ground, shadowed ground, sunlit crown, shadowed crown, as shares of the pixel | each 0 to 1 |

Bruneton and Neyret's own symbols map onto these: their R is r, their H is a crown's full height
(2b), their B the stem's height (h − b), their h = H/R and b = B/R; their A is the mean horizontal
area (πE[r²], the π lost in the extraction) and their λ the density.

**The four shares.** The ground seen is the gap in the view's shadows of the crowns, and the ground
seen and lit is the gap in both shadows at once, which share the overlap O of a crown's two shadows:

- k_g + k_ḡ = exp(−m sec θ_v′)
- k_g = exp(−m [sec θ_i′ + sec θ_v′ − O(θ_i, θ_v, φ)])
- k_t + k_t̄ = 1 − exp(−m sec θ_v′)
- k_t / (k_t + k_t̄) = (1 + cos ξ′)/2 for one isolated sphere; with crowns shading each other it is less, which is Li and Strahler 1992's subject (its abstract: the shadows crowns cast on the background and on one another dominate a canopy's brightness)

with, in the standard published form (not read in a source's own text on the day):

- cos ξ′ = cos θ_i′ cos θ_v′ + sin θ_i′ sin θ_v′ cos φ, the phase angle between sun and view
- D = sqrt(tan² θ_i′ + tan² θ_v′ − 2 tan θ_i′ tan θ_v′ cos φ), how far apart a crown's two shadows fall, in units of its height
- cos t = (h/b) · sqrt(D² + (tan θ_i′ tan θ_v′ sin φ)²) / (sec θ_i′ + sec θ_v′), held to [−1, 1] (Lucht 2000 says so in its text: outside it there is no overlap)
- O = (1/π)(t − sin t cos t)(sec θ_i′ + sec θ_v′), the overlap as a multiple of πr²

Two limits check it. At the hotspot D = 0, so t = π/2 and O = sec θ′: k_g equals k_g + k_ḡ, every
ground point seen is lit. Far from it cos t holds at 1, O = 0, and the two gaps are independent,
k_g = exp(−m sec θ_i′) exp(−m sec θ_v′).

**The kernels** are those exponentials to first order in m with the four radiances tied (sunlit
crown and sunlit ground alike), which is what makes them linear in a fitted weight. The sparse one,
reciprocal in sun and view (Lucht 2000: the sunlit part taken as varying with 1/cos θ_i is what
makes it so): K_LSR = O − sec θ_i′ − sec θ_v′ + ½(1 + cos ξ′) sec θ_i′ sec θ_v′. The dense one, in
its standard form: K_LD = (1 + cos ξ′) sec θ_v′ / (sec θ_v′ + sec θ_i′ − O) − 2. Wanner et al. 1997
(read) say what each is for: the sparse kernel is driven by how shadows appear and hide, the dense
one by the sunlit crowns under mutual shadowing in both directions.

**On a slope** (Schaaf, Li and Strahler 1994, abstract: the slope and the sun's angle distort the
shape of a flat stand's reflectance; the working is Bruneton and Neyret's eqs. 2–6, read). A
vertical scaling S of 2r/H makes every crown a sphere and a rotation turns the scaled ground's
normal S⁻¹n upright; neither changes the four shares, so a sloped stand of upright trees is a flat
one at transformed angles and density: cos θ_v′ = u(Sv)·u(S⁻¹n), cos θ_i′ likewise with l, φ′ from
the two, the density λ′ = λ · u(S⁻¹n)·u_z (u the unit vector), and the stem's ratio carried the
same way. Ten parameters reduce to six, which is what makes the paper's tables small.

**The hotspot and its width.** There are two, at two scales. The trees' own is the overlap above:
O falls from sec θ′ to 0 as D grows to about (sec θ_i′ + sec θ_v′)/(h/b), so its width is set by a
crown's height over its size, and at h/b = 2 near 30° that is tens of degrees (my arithmetic from
the formula, not a source's number) — a broad brightening away from the sun, which is the
forest's "brighter facing away from the sun". The leaves' is narrow and is not in the model at
all: Jiao et al. (read) fit it as a factor (1 + C₁ e^(−ξ/C₂)) on the volume kernel, after Chen and
Cihlar 1997, over POLDER's data with C₁ from 0.3 to 1.2 and C₂ from 1° to 6° (an optimum of C₁ 0.4,
C₂ 4.5° on one tile)†, and cite Bréon et al. 2002's factor with a characteristic angle ξ₀ of 1° to
2°, 1.5° typical†; Jiao et al. also find the kernel's h/b and b/r barely move the hotspot across
their reasonable range. Bruneton and Neyret's hotspot term F = 1 − a₁[1 − exp(−a₂ ξ)] is the same
shape, with a₁ = 0.2 and a₂ = 20† (a width of 1/a₂ rad, 2.9°) in their comparison with Liang and
Strahler 1993's radiative-transfer plots.

**Where it fails**, as the sources say it:

- **A low sun.** As sec θ_i′ grows, m sec θ_i′ passes 1, the lit ground goes to nothing, and the
  crowns shade each other: the isolated sphere's (1 + cos ξ′)/2 overstates the lit crown. That is
  Li and Strahler 1992's mutual shadowing and the reason the dense kernel exists. Wanner et al.
  1997 neglect adjacency "unless the mosaic is very fine or the zenith angle very large". Lucht
  2000 reports the kernels' albedo integrals fit to 80–90°, which is about integrals, not about the
  shares at one low sun.
- **Clumped or regular stands.** The exponentials are the Poisson field's. Bruneton and Neyret
  (read) note that a Poisson-disk field leaves 1 − λP uncovered rather than exp(−λP) and that the
  gap depends on the shapes; Chen and Leblanc 1997 (abstract) replace the Poisson field by a Neyman
  one for patchy boreal stands and treat the hotspot through a gap-size distribution.
- **Crowns that are not spheroids.** Li and Strahler 1985 and 1986 used cones (the 1985 report:
  random, freely overlapping cones with lognormal heights; inversion worked, less well for the
  denser stand at 80 m pixels); the kernels use spheroids; Lucht 2000 (read) says a crown's shape
  moves the reflectance more than its height does.
- **Opaque crowns.** Light through a crown (silverlining, self-shadow inside it) is not in the
  model; Bruneton and Neyret add an exponential attenuation exp(−σ‖p_l − p_v‖) inside a crown and
  measure the lit share with it.

## What Bruneton and Neyret precompute

They keep the shares' form and **replace the analytic parts by tables measured on the real tree**,
which removes the Poisson, spheroid and opacity assumptions at once:

- **G(θ_v, θ_l, φ, λ′)**, 4D: k_g, measured by rendering a patch of their near form (the z-field)
  scaled vertically by 2/h and counting lit, seen ground; k_g + k_ḡ = G(θ_v, θ_v, 0, λ′).
- **T(θ_v, θ_l, φ, λ′)**, 4D: k_t/(k_t + k_t̄), measured the same way with the foliage's attenuation
  in place of the lit-or-not test.
- **D(λ′)**, 1D: the ground's sky visibility under the stand, an integral of G over the hemisphere.
- **E(θ_v, λ′)**, 2D: the crowns' sky visibility averaged over their seen part.

Eight densities and sixteen of each angle, about 10 minutes on a GTX 470, **131 kB in all**† for one
tree model, aspect, distribution law and foliage density (which is about two bytes an entry over
2 × 16³ × 8 + 8 + 16 × 8 entries: my arithmetic). A spatially varying aspect adds a dimension to D
and E only, since G and T are taken on rescaled trees. At run time a far pixel is eq. 13:

L = k_g Ī_g + (k_g + k_ḡ) J̄_g + (1 − k_g − k_ḡ) [ (k_t/(k_t + k_t̄)) Ī_t + J̄_t ]

with Ī the sun's part over the lit part and J̄ the sky's over the seen part, from the same lighting
as their near trees, so the two models agree in the mean. Around it: a coverage map of one small
disk a tree, so that the far shade puts crowns where the trees stand (λ replaced by δ(x)/A); the
switch from trees to the shade **where a tree is about 3 pixels**†; smoothstep transitions inside each
model and between them; and one coverage mask a tree, since a shared mask covers a rather than
1 − (1 − a)ⁿ (noted on R156). Their check is the one R412 puts first (their Fig. 7): a patch's
radiance against distance at several view directions, as a ratio to the near value, close to 1;
the shade cost 0.6 ms of a 30 ms frame at 1024 × 768†.

## What a far tile already holds

Read in `systems/renderer/include/systems/renderer/far_forest.h`, `src/far_forest_build.h` and
`src/far_forest.cpp`:

- **`FarForestTile`**: `key`, `x`, `z` (the world tile), `mesh`, `instance`, **`trees`** (instances
  merged), `triangles`, `corner`, **`foot_y`** (the trees' mean foot height, weighted by height²),
  **`foot_spread`** (its weighted RMS), and its run of **`FarTileMix`** (`mesh`, `weight`: each
  source mesh's share of the tile's height²). `FarForestData` adds **`tile_size`**, `mesh_lean`
  and the stats.
- **Per source mesh, at load** (`make_form`, a `FarForm` that is not kept): the coarsest form's
  positions, normals, UVs, per-triangle material and **`height`**, the mesh's whole vertical
  extent. **Per instance**: `FarForestInstance` (`mesh`, `transform`, `origin`) and `FarForestFit`
  (`scale`, `anchor`); the placed height (`form.height × fit.scale × largest_scale`) is computed in
  `build_far_forest` and kept only in the `TileJob`.
- **Per material** (`domain/assets/gltf.h`): `alpha_mode` (`k_alpha_mask` for the foliage) and
  `alpha_cutoff`. The star's atlas alpha is the crown's baked coverage (flora.md, "The impostor chain").

So **λ is there** (`trees / tile_size²`), and the ground's height under the stand nearly is
(`foot_y`, `foot_spread`). **Missing, and all measurable at load from properties of the asset**:
a mesh's crown radius r, half-axis b and centre height h — the horizontal RMS radius and the
vertical extent of its finest level's alpha-masked clusters about its fitted axis, so the key is
the material's alpha mode and never a generator's name (a mesh with no masked material is fitted
to its bounds as one opaque crown); a tile's E[r²], which needs each tree's scale (in the `TileJob`
and not kept: `tile_lean_mix` normalises the height² away); and a tile's ground plane, a least
squares fit through its feet (x, z, y), which `tile_lean_mix` could fit beside `foot_y` from the
same placements with no cache field. The ground's normal at a pixel the resolve already has.

## The measurement, designed and not flown

**What it measures**: the mean linear radiance of a fixed patch of stand against the camera's
distance, the view's direction held, for several bearings from the sun, as a ratio to the nearest
distance flown; and the same pose's ratio between configurations, so that each hand-off's step and
the far forest traced, untraced and absent can be read off one table.

**The scenes, the engine's own.** (1) **A dense stand**, written by the flight beside its outputs:
`content/test-scenes/streamed-forest`'s four species (`content/flora/oak.flora.json`,
`birch.flora.json`, `spruce-tall.flora.json`, `spruce-young.flora.json`), its 32 m tiles and four rings (48, 192, 512, 1,088 m), but 9,000 trees on a disc
of 400 m (λ ≈ 0.018 m⁻², m near 1 for 4 m crowns) over all but flat `Waves` ground, so the patch is
a plane and the reducer's projection exact. (2) **`streamed-forest` itself**, read as it is: 3,000
trees on 950 m, λ ≈ 0.001 m⁻², the sparse end. Neither names a sky, so `--sun 0,30` sets the sun
(azimuth 0, elevation 30°) and the exposure is fixed. Other candidates read and set aside:
`elder-grove` and `grove` (too few trees for a stand), `dense-slope` (a sward, not trees), the
forest proof of concept (not the engine's; read as text only).

**The poses.** Six sets of a depression angle δ and a bearing β from the sun (β = 0 the camera on
the sun's side, looking with the light: the back-scatter side; 180° looking into it): δ 60° at
β 0; δ 30° at β 0, 90 and 180 (at the sun's own elevation, so δ 30°, β 0 is the hotspot); δ 10° at
β 0 and 180, the grazing views a walker on a hill has. Distances on √2 steps from 40 m to 5,120 m,
each set starting where the eye is 35 m above the ground (over the crowns) and δ 10° stopping at
3,620 m; inside 400 m three patch centres a step and their mean, beyond one. A patch is 128 m
across and 128 m (δ 10°: 512 m) along the view. 124 poses a scene; each is a camera-path key held
0.2 s and a marker, and engine-view's marker captures draw eight frames at each marker's camera
with the world's ring completed there before the picture (read in `apps/engine_view/main.cpp`).

**The configurations**, every one `--offscreen --width 3840 --height 2160 --present-format linear`
(the exposed radiance before any curve, as an EXR), `--sun 0,30`, the derived data and materials
named, accumulation off (no temporal sampling in a measurement). Every flight, the timing flight
included, is at native 3840 × 2160 with no upscaler or reconstruction (owner, 2026-11-14).

| Name | Flags | What it is |
|---|---|---|
| traced | `--raster rt --shadows rt`, micromaps on | today's far forest: traced, cascaded |
| far-off | the same, `--far-forest off` | nothing past the ring |
| traced-hw | `--raster hw --shadows rt` | the rasterized picture with traced shadows: the reference the untraced proxy is read against |
| untraced-proxy | `--raster hw --shadows hybrid --shadow-ray-distance 1050 --shadow-ray-band 0 --shadow-distance 1050`, read against a `--raster hw --shadows rt` run of the same poses | no receiver past 1,050 m is shadowed: a stand-in for an untraced far forest's far ground and crowns, until the far tiles can carry the policy bits (then a flag of their own replaces it). It runs only on the rasterized path, because on the ray path `--shadows hybrid` is rays alone (`resolve_settings`). It keeps a far tree's shadow on a receiver nearer than 1,050 m, which an untraced far forest would not, and it unshadows the outer ring's last tile and any far relief |
| untraced | `--raster rt --shadows rt --tunable renderer.far_forest.stand_light=untraced`, micromaps on | the far forest untraced and in no cascade on the ray path (R412 part 1, written 2026-12-20, not yet compiled or run): the arm itself, which replaces the proxy where the setting exists; read against traced at the same pose |
| csm | `--raster hw --shadows csm` | the raster path's far forest, in the two farthest cascades |
| traced-bounce | traced, with `renderer.gi.mode=bounce` and its guide | the owner's lighting, for the ratio with the bounce in it |

**What is read and how it is reduced.** Each marker's EXR; the patch's four ground corners
projected through the pose's camera (55° vertical field, the frame's aspect); every pixel centre
inside the quad taken; luminance Y = 0.2126 R + 0.7152 G + 0.0722 B averaged; the centres' mean and
spread. Per configuration and set: the ratio of each distance's mean to the set's nearest; per pose:
each configuration's mean over traced's. Each row is labelled with the hand-off its distance lies in
— the ring of the patch (by the distance to its centre) or the far forest, and the oak's foliage
levels at 4K (renderer.md's 1080p switch distances doubled: cards from 56, 344, 576 and 842 m, the
star from 868 m) — so a step between two rows that straddle a boundary is that hand-off's. The
reducer writes a CSV and a Markdown table and keeps, of each configuration's EXRs, only the four
the row's acceptance wants (the hotspot set and the into-the-sun set, nearest and at 1,280 m); a
4K half-float EXR is tens of megabytes, and the whole flight's would be tens of gigabytes.
A second, short flight times the far forest's cost (traced, traced-hw, untraced-proxy, csm: the δ 30°, β 90°
poses past 1,280 m held 2 s, `--benchmark` with three repeats and `--wait-quiet`), and the reducer
copies the GPU medians of its summary.

**What closes the row**, as the row says: the ratio within a few percent at every distance and
bearing for the configuration the far forest is to ship in. What would make the design below
wanted: the untraced proxy's far ratio departing from traced's by more than that, most likely on
the into-the-sun set, where the shadowed parts dominate.

**The flight's files** (PowerShell 7, read-only of every tracked file, never run on 2026-12-18), in
`$env:ENGINE_LOCAL_ROOT\coordinator\b99\R412\`: `fly-r412.ps1`, the wrapper — no parameters, run
from a checkout's root with `msvc-release` built, every configuration's argument list holding
`--offscreen` or it stops, and the whole under `tools/gpu-lock.ps1 run`; `r412-flight.ps1`, the
scene, the path, the runs and the per-configuration reduction; `r412-reduce.ps1`, the reducer (its
EXR reader is C# compiled by `Add-Type`, ZIP and uncompressed scanline files). What was not checked
because nothing ran: that a scene outside the checkout reads meshes by absolute path, that marker
captures honour `--present-format linear` as `--capture` does (that `--shadows hybrid` is rays
alone under `--raster rt` was found on reading, `settings.cpp`'s `resolve_settings`, and the
proxy moved to `--raster hw`; the flight's files written on 2026-12-18 still fly it under
`--raster rt` and are to be changed to the table above before they run), the exact tunable names for accumulation and the bounce, and the summary's field
names; each is a line the builder reads in the first run's log. The dense stand's load is the
memory cost to watch: `turnover.json`'s 30,000 trees and scatter took 35 GB of commit.

## The design, behind a switch that is off

**The switch**: `renderer.far_forest.stand_light`, `off` by default, then `statistics`, later
perhaps `shade`. Since R412 part 1 (2026-12-20, written, not yet compiled or run) it exists with
`off`, `untraced` (the far tiles untraced and in no cascade, nothing else: the measurement's arm)
and `statistics` (refused by name at the load until the term below is built); the bits are written
where every mesh's policy is, `mesh_caster_policy`, rather than beside it in `GpuScene::create` as
first planned here, so that the pair accounting and the GPU scene cannot disagree
([renderer](../subsystems/renderer.md#the-far-forest), "How it casts"). The owner, 2026-12-19:
`shade` is a later step and only for a world larger than 2 km. Off builds no record, uploads nothing, compiles the resolve's far-stand branch out
(a specialisation, not a uniform branch), and gives the far tiles today's bits, so the default
frame is the bytes it is. On, the far tiles take `k_instance_untraced` and no cascade (the
mechanism above), and the resolve lights what the rays no longer reach:

- **A far crown's pixel** (its instance is a far tile). Its point in the tile's mesh space (the
  tile's corner is its origin, so no world position is formed, ADR-0053), its height z above the
  tile's ground plane, and the tile's stand: λ, E[r²] and the crowns' b/r and h/b by the tile's
  mix. The other crowns between it and the sun are a Poisson field over the part of the crown
  layer above it, f(z) = clamp((h + b − z)/(2b), 0, 1) of it, so the sun reaches it, given that the
  camera sees it, with probability V = exp(−m f(z) [sec θ_i′ − O_z]), where O_z is the overlap
  above with h replaced by the depth h − z: 1 at the hotspot, the independent gap away from it. The
  crown's own side is the baked normal's N·L as today; V replaces the ray's answer. The sky's
  visibility is the same gap averaged over the hemisphere, 2E₃(m f(z)), a 1D table.
- **A ground pixel under a far tile**: z = 0, f = 1, so V is exactly k_g/(k_g + k_ḡ); its tile is
  found from the eye's tile and the pixel's offset from the eye in whole tiles (integers, as a
  `WorldCell` is), in a grid of record indices over the far forest's tile bounds.
- **`shade`** (a later step, and the owner's to choose, below): past the distance where a tree is
  about 3 pixels a far tile is not drawn, and its ground pixel takes eq. 13 whole, with G, T, D and E
  measured once per mesh mix (`FarTileMix`) on the near forms — the engine's version of the paper.

**What it holds resident** (estimates, at the v23 region's 1,812 far tiles): a tile's record of
32 bytes (its plane, λ, E[r²], the mix's crown ratios packed, its table index), 58 kB; the grid,
4 bytes a tile over the forest's bounds, a few kB; a mesh's crown record, 16 bytes over 251 meshes,
4 kB; the E₃ table, 256 bytes. `shade` adds 131 kB† a table set (the paper's size), a few sets a
world. Nothing that grows with the screen.

**What a pixel costs** (an estimate, not a measurement): a record and a grid read, three tangents
from cosines, one arccosine and its sine, two exponentials and a table read — of the order of a
hundred instructions on the far pixels alone. At 3840 × 2160 with every pixel a far one, 8.3 M
pixels × ~100 instructions is about 1 × 10⁹ lane-instructions, some tens of microseconds of an RTX
5090's arithmetic, and plausibly 0.05 to 0.1 ms with its memory traffic; a frame with a third of its
pixels far, a third of that. Against it the untraced far forest saves its caster entries and every
shadow ray's hits on it. In a frame whose picture is rasterized it also saves its drawn entries in
the per-frame chain; in a traced-primary frame (`--raster rt`) those stay, because the primary rays
must meet it (`k_cluster_records_untraced_drawn`). It also saves its cascade draws (0.16 to 0.32 ms
at 1080p, the far forest's measurement). The far tiles held 30,000 to 56,000 pairs before the cull
at the v23 poses, and they added 8,060 to 27,348 visible pairs to a traced frame (the ridge's and
the south lake's, [far forest](far-forest-2026-10-31.md)'s rt rows). The
flight's cost column is what turns this into a number.

**What stays open until the flight**: whether the step exists at all (the far forest traced may
already hold the ratio, in which case untraced costs a step and `statistics` is what buys it back);
whether the hand-offs inside the ring (the card levels, the star, the cross) step more than the
traced-to-untraced change does, in which case the first work is theirs; whether a resolved crown's
mean shadow, without the blotches a crown's own shadow makes at 1–3 km at 4K (a 4 m crown's shadow
is about 9 pixels at 1 km), reads right; and the slope, which neither scene tilts (a third scene on
a plane of 15–30° is the next flight).

## Questions for the owner

1. **Past the ring, should far trees keep their own shadows or take the stand's average?** Kept
   (traced, as today), the far stand shows each crown's shadow blotch out to the horizon and costs
   its shadow rays and its share of the ray tracing structures every frame; averaged (the
   `statistics` setting), no far tree casts a shadow, while the stand's mean brightness by bearing,
   the bright patch facing away from the sun and the dark ground under the crowns are kept by
   formula, for an estimated 0.05–0.1 ms at 3840 × 2160 (an estimate from instruction counts;
   nothing has been measured), and the blotches go. Recommended: decide on the flight's table; if
   the untraced stand's brightness departs from the traced one's, use `statistics` past the ring.
2. **Past the distance where a tree is about 3 pixels (about 15 km for a 20 m tree at 4K), should a
   stand be drawn as shade on the ground with no tree at all?** Yes removes the masked leaf cards
   that shimmer at that distance without temporal sampling and cost the traced path most (roadmap
   row R156, `docs/roadmap.md`), and loses the trees' silhouettes on far ridgelines; no keeps the
   far trees as the flat crossed cards they are drawn as today. Its frame cost here is not estimated
   (the paper's own figure, 0.6 ms of a 30 ms frame at 1024 × 768, is not yet checked a second
   time); it holds about 131 kB of tables a mix of meshes, the paper's size.
   Recommended: yes, as a later `shade` setting, but only once a world is larger than the proof of
   concept's 2 km region, which today never draws that far.

**Answered (the owner, 2026-12-19).** The second as recommended: yes, a stand past that distance as shade with no tree, a later `shade` setting and only once a world is larger than 2 km. The first waits for the flight's table, as recommended.
