# An eye under a body's surface (W370, 2026-12-18)

**What was seen** (the forest proof of concept's need 205, the owner's v84 walk, mark 14): the eye flown 0.7 m under `mountain-lake-east-extension` (level −2.0 m) at (−91, −2.7, 199). The surface overhead is drawn from below as a rippled ceiling; the bed under it is dry ground in clear air; and to one side a second water surface with a shore of its own lies lower than the eye, where the forest names no body there below −2.0 m.

**What this page is.** A diagnosis read from the source, a grounding read at its sources, and a design behind a switch that is off; [as drafted](#5-as-drafted-2026-12-22) says where the code written from it differs. Nothing was compiled, run or captured for it: every finding below is **read, not run**, or **cited**. The forest's scene (`world/v84/base.json`) was read as text: its `water` and `water_channels` blocks, nothing loaded.

## 1. The stray lower surface: the open sea's plane under the lake

### Every kind of water surface, and which can stand below a body's level

| Kind | Where it is made | Can it stand below a body's own level, inside or beside its outline? |
|---|---|---|
| A body's mesh, at any level of detail | rest pose at the level (`build_mesh`, `build_polygon_mesh`, `build_fill_mesh`); lifted by the pool's water stage, `water_vertex_lift` (`domain/gfx/shaders/water_waves.slang`, 761 to 789) | **No.** Offshore the lift is the tide, the setup and the waves (centimetres on a lake under 3 m/s); inside the swash's band (0.2 R + 5 cm of depth) the vertex is the sheet's surface, `water_sheet_surface` (729 to 733), at most `k_water_bank_park` (5 cm, line 249) under ground that stands within that band of the level. A coarser cluster's vertices are original ones, lifted by the same rule, and a triangle never stands below its lowest vertex. Read. |
| A far level's water | none exists | **No.** The far terrain levels carry no water geometry (`far_tile.cpp`, `terrain_rings.cpp`, `terrain_tiles.cpp` read no body); water.md's "Why not a far water level of geometry" is why. Read. |
| A channel's or a stream's sheet | `water_channels`, one ribbon a solved line | **Not here.** The nearest is `region link 29`, whose last station is (−136.768, −2.008, 182.161), 48.8 m from the eye, 5 mm deep; no station of the 539 lines within 148 m of the eye is lower than −2.008 m (read from the scene's block). A sheet at −2.008 m is above an eye at −2.7 m: from below it would be a second ceiling 8 mm under the lake's, not a floor. |
| Live water's grid | `shape.grid`, stood at bed plus depth by the pool (water.md, "A body drawn from the live state") | **Not here.** The scene's one grid, `shaded-pool live`, lies at x −13.5 to −6, z 25 to 33, 180 m away. A grid's rest pose is parked 5 cm under its deepest ground. |
| A region link between bodies | the forest's `region link` names | Channels (above) and the same names' carving in `terrain.edits`, which is ground, not water. |
| **The open sea's analytic plane** | `open_water_pixel` (`domain/gfx/shaders/visibility_resolve.slang`, 1728 to 1804), asked for an empty pixel (1957) and for every pixel that is not water (2174 to 2180) | **Yes, anywhere.** It is drawn wherever the pixel's ray meets the open body's level before the pixel's own surface and the eye is above that level (1736, 1739). Nothing asks whether the ray reaches the plane through air or through another body's water, nor whether the hollow is the sea's. |

**The finding** (read). The forest's `eastern-sea` is open, at −6.0 m (its polygon spans x 1,120 to 6,144). Under the lake the eye at −2.7 m is above −6.0 m, so every pixel of the lake's bed below −6.0 m in view is drawn as the sea's water at −6.0 m — shaded as from above, the sky reflected — with a shore by depth where the bed rises through −6.0 m (`water_edge`'s open fade over `k_water_calm_depth`, 25 cm). That is a second surface with a shore of its own, lower than the eye, where no body is named. From above the lake it never shows: the lake's surface is a water pixel, which never asks (2174). From above anywhere else it is the documented flooding of every hollow below −6.0 m the eye can see (water.md, "To the horizon", "What it does not do").

**What is not known**: whether the lake's bed in that view is deeper than 4 m under its level, which the finding needs. Nothing read gives it (the forest's v42 report puts the lake's profundal mud below 2.5 m). It is settled by the `.depth` header's `depth_max` for the lake's map in the forest staging's derived data (over 4.0 m), or by mark 14 flown twice, once with `--tunable renderer.resolve.diagnose=524288` (R319's bit: the open sea's test taken out, a measurement picture, traced only): the lower surface goes and the bed shows where it stood.

### How a builder confirms it on a scene of the engine's own

The shore test's basin (`systems/water/tests/resolve_class_water_tests.cpp`, `k_basin`) deepened, with an open body at a lower level off in a corner over dry ground. `scene.json`:

```json
{
  "format": "engine.scene.v1",
  "name": "w370-under",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 8}]},
  "water": [
    {"name": "pond", "level_m": -1.5, "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
     "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5, "wet_m": 1.0, "foam_m": 0},
    {"name": "sea", "level_m": -3.0, "open": true,
     "shape": {"polygon": [[20, 0, 20], [28, 0, 20], [28, 0, 28], [20, 0, 28]]}}
  ]
}
```

`under.json`, the eye 0.7 m under the pond looking down across the floor:

```json
{"format": "engine.camera-path.v1", "name": "under", "interpolation": "Linear", "fps": 60, "znear": 0.1,
 "keys": [{"time": 0, "position": [4, -2.2, 0], "ground": false, "target": [-6, -6.5, 0]},
          {"time": 1, "position": [4, -2.2, 0], "ground": false, "target": [-6, -6.5, 0]}]}
```

From the checkout root, `$s` the folder of the two files and `$out` one of the builder's:

```
build/msvc-release/bin/engine-view --scene $s/scene.json --camera-path $s/under.json --offscreen --audio off --frames 30 --width 1920 --height 1080 --raster rt --shadows rt --capture $out/under.png
build/msvc-release/bin/engine-view --scene $s/scene.json --camera-path $s/under.json --offscreen --audio off --frames 30 --width 1920 --height 1080 --raster rt --shadows rt --tunable renderer.resolve.diagnose=524288 --capture $out/under-no-sea.png
```

Expected by the reading: the first draws a water surface at −3 m with a shore round the basin's floor; the second draws the floor there, and the two differ only in pixels whose ground lies below −3 m. The same pair with the eye at (4, 3, 0) is the same bytes inside the pond's outline. If the eye stands under the basin's floor, move it towards the rim; if the load refuses the sea over dry ground, lay its square across the basin's outer slope where the ground is just above −3 m.

### The mend, and the case that holds it gone

Two rules, either of which removes it here, and both are wanted:

- **W325's dry mask** (W302's design, [open-water-reach](open-water-reach.md)): the cells below the sea's level that a flood from its outline and the domain's border does not reach are dry, and `open_water_pixel` past the depth map's square reads them. The lake's bed below −6 m is reached only if it is joined to the sea through ground below −6 m, which reading cannot tell; if it is not, the mask mends this from above and below. W325 is open.
- **This row's rule**: an eye in a closed body's water sees no other body's plane. It needs the in-water answer the medium needs (below) and holds where a hollow is joined to the sea and a closed body stands over it anyway. It is a wrong picture removed, so it is not behind the medium's switch.

**The case** (a GPU case beside `refract_scene_tests.cpp`): the scene above loaded; the eye under the pond; the frame with the sea's test taken out (`renderer.resolve.diagnose` 524288) the same bytes as the frame without (no pixel is the sea's), where before the mend they differ in every floor pixel below −3 m; from above the pond, the same pair the same bytes before and after.

## 2. Why the bed is dry and the ceiling a mirror (read)

- **The ceiling.** `water_pixel` (visibility_resolve.slang, 1411 on) takes `view = normalize(-from_eye)` and the wave normal facing up, and nothing asks which side of the surface the eye is on. From below n · v is negative; `water_radiance_volume` (`water.slang`, 611 to 612) clamps it to `k_min_n_dot_v` = 1e-4 (`brdf.slang`, 23), where Schlick gives F = 0.9995, and the reflected view is folded above the horizon (`water_reflected`, 324 to 328). So the ceiling is the sky mirrored at the waves' normal with the sun's glitter, and the water under it weighs 5 × 10⁻⁴: a rippled sky.
- **A body the pool does not lift — one with no depth map, or with neither a run-up nor a tide (`gpu_scene.cpp`, the loop over the bodies the pool lifts), which for a closed body means windless — seen from below has no ceiling at all.** Its mesh is built with normal cones, the cone test is on by default (`RenderSettings::cone`, `settings.h`, 146), and a rigid instance of uniform scale has its back-facing clusters dropped from the picture, which is every cluster of a level pool seen from under it; the sky, or an open body's plane if one lies lower, shows through. The lake has a 3 m/s wind, so it is a deformed instance, the cone test does not run, and its ceiling is drawn. Read, not run.
- **The bed** is an ordinary ground pixel shaded by the opaque path. Its wetness is the band's, which reads only ground at or above the level (`water_wet_saturation`, water.slang, 750 to 753: `height >= 0`), so under the level its saturation is 0; W161's wet bed lives in `water_pixel_volume` (visibility_resolve.slang, 1104) and is reached only through a water pixel. The sun reaches it unrefracted and undimmed (a body's mesh is untraced since S107, `mesh_caster_policy`), and the only medium between it and the eye is the air's.

So the water's medium exists only behind a water pixel seen from above.

## 3. The view from below, at its sources

**Snell's window.** Light from water meets the surface at θᵢ and leaves at θₜ with sin θₜ = n sin θᵢ; past the critical angle θc = arcsin(1/n) none leaves and the reflectance is 1, total internal reflection, and the whole sky reaches the eye through a cone of half-angle θc, "Snel's cone" (Mobley, *Ocean Optics Web Book*, "The Level Sea Surface", oceanopticsbook.info, updated 2021-05-22; read). θc is 48.75° at the engine's n = 1.33 (`k_water_ior`), 48.61° at 1.333 and about 48° at Mobley's 1.34; the window spans about 97° of the view and holds the 180° above (Snell's window, Wikipedia, read as a summary). Inside it the sky is seen compressed and brightest near the zenith, falling to nothing at the rim where the air-side angle grazes; outside it the underwater scene is seen mirrored, or the water's own light where nothing is near. Radiance crossing into water rises by the **n-squared law**: about 0.979 × 1.34² ≈ 1.76 at normal incidence (Mobley, the same page; at 1.33 and the engine's F0, 0.980 × 1.769 = 1.733).

**Fresnel from below.** The reflectance of unpolarised light at a level surface is R = ½ [sin²(θᵢ − θₜ) / sin²(θᵢ + θₜ) + tan²(θᵢ − θₜ) / tan²(θᵢ + θₜ)], one expression for light arriving through the air and through the water, and 1 for a ray in the water at or past θc (Mobley, "The Level Sea Surface", eq. 5; read 2026-12-21). Both terms are squares over squares, so swapping the two angles changes nothing: the reflectance of light from the water at θᵢ is that of light from the air at θₜ. That is **our reading of the equation**, which the page does not remark on. So the engine's Schlick is taken at F0 = 0.0201 and cos θₜ, the air side's cosine; no source was found that states it for Schlick, and what holds it is the arithmetic. Against eq. 5 at n = 1.33 over every angle inside the window it is at most 0.060 out, at 48.4°, where the air side stands at 84° (Schlick's own error at grazing), and at 48° taken at the water side's cosine it would say 0.024 where eq. 5 says 0.394, a window with no dark rim. `water_eye_tests.cpp` holds both numbers.

**Along a line of sight under water.** The apparent radiance of a target at range r is L(r) = L(0) e^(−c r) + L_B (1 − e^(−c r)) for a horizontal view, c the beam attenuation, absorption plus scattering, and L_B the background water's radiance; the second term is the path radiance (Mobley, *Ocean Optics Web Book*, "Contrast", updated 2021-03-16; read). The body's extinction σₜ (absorption, scattering and turbidity's) is c, and the volume tier's single-scattering term already tends to L_B as the path grows, so **no second set of numbers** is needed. A black target is lost at a contrast of about 0.02 (the same page), r = ln 50 / c: at the default optics, σₜ = (0.48, 0.10, 0.07) per metre, **8.2 m in red, 39 m in green, 56 m in blue**; at a turbidity of 1, (1.41, 0.98, 0.89) per metre, 2.8, 4.0 and 4.4 m. Derived here from those two citations. The same page also gives Zaneveld and Pegau's observed black-target figure, r ≈ 4.8 / c (a threshold of about 0.01), which would make these distances about 23 % longer; this page uses the 0.02 threshold, the page's horizontal-viewing one.

**The light coming down** is the volume tier's: the sun refracted at the level surface (`water_sun_under`), foreshortened and let in at Schlick's share (`water_sun_in`, R277), dimmed by e^(−σₜ d / cos θₗ) to depth d; the sky's light by e^(−1.25 σₜ d). An eye at depth dₑ looking along a ray whose depth grows by μ a metre sees in-scatter ∫ σₛ E(dₑ + u μ) e^(−σₜ u) du, which is `water_volume`'s own integral times e^(−σₜ dₑ / cos θₗ) for the sun and e^(−1.25 σₜ dₑ) for the sky, with μ negative looking up. **A limit the new use crosses** (read): `water_gather` (water.slang, 530) returns s for a ≤ 1e-5, which is right only near zero; today μ ≥ 0 there, so a is at least σₜ and the branch is never wrong, but looking up steeply a = σₜ (1 + μ / cos θₗ) is negative, where (1 − e^(−a s)) / a is larger than s, so the new use mends it.

**What published real-time treatments reduce it to** (cited, documentation read, no code): Unreal Engine's Single Layer Water takes scattering and absorption coefficients and a phase g (a Schlick phase) and integrates the volume per pixel (Epic, "Single Layer Water Shading Model", dev.epicgames.com); Unity HDRP 17.2 draws the underwater view as a full-screen pass, either by an analytic absorption formula or through its volumetric fog buffer, which gives light shafts with shadows, and decides the camera is under water by the body's volume bounds or the ocean's depth (Unity, "Underwater view", docs.unity3d.com); Crest draws a meniscus at the lens and planar reflections that include total internal reflection (crest.readthedocs.io 4.9, "Underwater"; the Crest 5 store page). The common reduction: Beer–Lambert and single scattering along the eye-to-hit length per pixel, shafts through a froxel medium, the surface from below as a refraction inside the window and a reflection outside it, caustics apart.

## 4. The design, behind a switch that is off

**The switch.** `renderer.water.underwater` (0, off). On, it sets a bit of the resolve's specialization word, as R273's bit 23 does, only for a scene with a body; off, every pipeline is the one the tree compiles without it, so the default path pays nothing. The registers the arm holds are paid by every pixel of a scene drawn with the bit, above the water too, so it is measured on a frame above water as well as under it (water.md, "The branch is in the water modules only").

**What is tested to know the eye is in water** — once a frame, on the host, not a pixel. The eye's world position (f64) is asked of `water::WaterQuery::sample`, the point rule a game module and the walker already use (`body_water_at`: a closed body inside its outline, a fill inside its flooded region, an open body in its outline or past it where the ground is below its level, and after W325 where its mask is wet). The eye is in water when the answer is wet and the eye stands below its level by more than the body's lift reach (the waves' and the tide's, which the GPU scene already pads the cull's spheres by), and out when it stands above by as much; between, the last frame's answer, so the view does not flicker. It keys on the scene's `water` block — an outline and a level — never on a generator's name or a mesh's. The host hands the renderer `FrameDesc::eye_water` (the body's water material, its level less the eye's height in the frame's space, flags); the renderer calls no capability (ADR-0027), and engine-view already holds the query (`Wading`, main.cpp). It goes to the resolve as a 16-byte row only the water modules declare, as the open sea's row did (`ResolveParams` 672 to 688 bytes, its size-table entry with it). Channels already answer through the same query (`channel_water_at`, `systems/water/src/query.cpp`, `WaterPoint::source` 2), and the sample keeps the deepest answer at the point; this design takes a body's answer (`source` 1) and leaves a channel's medium to a row of its own, a stream being centimetres deep; live grids do not answer the query yet (W360).

**A pixel, with the eye in water** (h the eye's depth; t_up = h / ray.y where the ray rises):

1. **The surface from below**: a pixel of that body's own water material, or any pixel whose t_up is nearer than its surface — an empty pixel, or a windless body whose clusters the cone test dropped — at the plane's point. The wave normal turned to the eye; where 1.33 sin θᵢ > 1 the reflectance is 1 and what it reflects is the water's own light along the downward view (L_B: `water_volume` with a black bottom over an unbounded path); inside the window (1 − R) n² (1.769 at 1.33; 1.733 overhead, where R is F0) times the sky along the refracted view (`sky_environment`) plus R times the water's own light. Then the eye's path over t_up.
2. **An opaque surface under the level**: its material decoded as now and lit as what the volume tier lights under the water — the ground by `water_volume`'s bottom term (the sun's beam refracted and dimmed, its shadow asked where that beam leaves the surface, the sky dimmed, saturation 1 by W161's rule), anything else by `water_refraction`'s hit model — then Beer–Lambert and the in-scatter over the eye's path to it. The exit point's sun query replaces the pixel's own sun ray rather than adding one.
3. **An empty pixel looking level or down**: L_B.

And the open sea's plane is not asked when `eye_water` names a body that is not the open one (part 1's rule); when it names the open body itself, its plane from below is case 1 past the outline. The optics are the body's own entry after its material (`water_optics_of`); the low tier, which has none, fogs to `deep` over `depth_fade_m`, its own numbers.

**What it costs at 3840 × 2160 traced — an estimate, not a measurement.** 8.29 million pixels. Cases 2 and 3 on every pixel: `water_volume` and the depth factors, set at the volume tier's measured 32 ps a water pixel (1080p, RTX 5090, 2026-10-18, others' CPU 6 to 14 %: an upper bound) — **about 0.3 ms**, give or take half. The exit-point query replaces one: about nothing. Case 1 untraced (the sky in the window, the water's light outside it): under 0.05 ms more. Traced (a ray a ceiling pixel, into the scene above in the window and the bed outside it): at R129's measured 2.3 ms for the lake filling half a 4K frame, about 0.55 ns a ray into the forest, **about 1.5 ms for a ceiling a third of the frame** (2.1 ms at R129's +3.15 ms with the hit's shadow; looking straight up, the ceiling the whole frame, 4.5 to 6.3 ms). R129's 2.3 ms is its figure with no hit shadow (water.md, "Where it goes: the reflection ray, not the shadow"), and a window ray that lights what it hits needs the larger one. **Memory**: the row's 16 bytes; nothing resident.

**The faithful medium, and why it is not taken first.** The design reuses the volume tier's isotropic single scattering (the 1/4π in `water_volume`, `water.slang`) with no shadowing along the eye's path. Seen from under water, the faithful form differs in two ways that show: water's scattering is strongly forward-peaked (Petzold's measurements, by the page's reader's knowledge; not read here), which gives a bright glow round the sun's refracted direction inside the window; and the in-scatter is shadowed, which gives the shafts. Its form is a forward-peaked phase function fitted to measurements, and the in-scatter shadowed through a froxel medium. Its cost cannot yet be estimated: the froxel medium is the volumetrics capability's and is not built, and the phase function's fit is not read. The isotropic, unshadowed form is taken first because it is the term the bed seen from above already draws, so the medium from below and from above agree on one set of numbers, it costs no new pass, and what it misses is a glow and shafts rather than a wrong colour or a wrong distance; the faithful form is judged against it once the volumetrics medium exists.

**What it leaves**: caustics; shafts (the froxel medium at `AfterResolve` given a water medium below the level — volumetrics is its own capability, and this is ocean-surface's "Underwater, designed" second bullet); the waterline across the lens; bubbles; what the eye sees of a body's underside's foam.

**What swimming (S86) would need from it**: the same in-water answer every tick for the head and the chest, through the one function, so the picture and the body agree; the surface's height at a point on the CPU, the lift (`water_vertex_lift` is mirrored in double only in a test header, `water_reference.h`, which the module would take or a host would read back), for the head crossing the waterline and for buoyancy; the hysteresis band above; the walker's chest wall (water.md, "Wading") replaced by floating; and the split view at the waterline, which this design leaves.

## 5. As drafted (2026-12-22)

Written from the design above, built 2026-12-22 and **not yet drawn on a card**; the behaviour is [water.md](../subsystems/water.md#an-eye-under-the-water)'s. Where it differs:

- **The switch is a constant and not a bit.** Every bit of the resolve's diagnostic word is taken, so it is `gfx::k_spec_water_underwater` (370), folded by the driver as a bit would be. The fullest resolve pipeline then holds twelve constants, inside `gfx::k_max_specialization`.
- **The n² gain is not written.** Radiance under the surface is n² the air's, and a camera looking out of a flat port divides by n² again as the light leaves the water, so the window's sky is (1 − R) times the sky. The volume tier's light under the surface already leaves the factor out, so the two agree, and nothing steps in brightness as the eye crosses. The frame's exposure is not touched. An eye in contact with water would keep the factor's angles and not its gain: a choice for a camera, written down so it can be made otherwise.
- **The body reaches the resolve as its scene instance**, plus one, in the flags' bits 2 to 31, all that were free, and not as a material: the instance gives the material, the optics after it and the place the waves are taken from. An instance past 1,073,741,822 is left unnamed and draws no medium ([water.md](../subsystems/water.md#an-eye-under-the-water)).
- **Every number of the medium that is not above is the volume or the low tier's own, reused**: the sky's light scattered back at 0.25 of itself and let in at 1 − r_e = 0.934, a bed with no layers at the default porosity of 0.5 and wet whole, the 0.25 m of `k_water_calm_depth` over which the sun ray's origin runs back to the bed at a waterline, 1,000 m for an unbounded path, and the low tier's 3 / `depth_fade_m`. Chosen here and read nowhere: the 0.1 m band and the 0.01 under which a segment is taken at its middle, whose error is at most 0.01² / 24 = 4 × 10⁻⁶.
- **A live grid's body does answer the query** (read, not run), at its still level and not from its live state, against section 4's last line on it.
- **The integral is one closed form for every direction**, (e^(−e₀) − e^(−e₁)) / a with the exponents at the path's two ends, a = σₜ (1 + k μ), and the path's middle where |a s| is under 0.01: it needs no mend of `water_gather`, which is left as it was. Against a 4,000-step sum it is within 5 × 10⁻⁶ over the ranges the test walks (a scratch calculation in double, 2026-12-22; `water_eye_tests.cpp` holds 1 in 10⁵).
- **The cost is still the estimate above.** What a frame above the water pays with the switch on is not estimated: the arm is in every class of the fold, and the plain module is not used.

## Questions for the owner

1. **The window**: should the circle of sky seen from under the water show only the sky (about 0.3 ms a 4K frame in all, an estimate), or also the trees and the shore above it, traced (an estimated 1.5 to 2.1 ms more where the surface fills a third of the frame, and 4.5 to 6.3 ms looking straight up, where it fills the whole frame; nothing measured)? Recommended: the sky first, the trace judged after.
2. **Outside the window**: should the mirror the surface makes there show only the water's own blue-green glow (no cost), or the bed and what stands in the water reflected in it, traced (about the same as the window's trace: 1.5 to 2 ms at 4K where that ring fills a third of the frame)? Recommended: the glow first.

**Answered (the owner, 2026-12-19).** Both as recommended: the window shows the sky alone first, and the mirror outside it the water's own glow first; each traced form is judged after, on its measurement.

## Not settled here

The lake's depth at mark 14 (above); the confirmation run; every cost (estimates only); whether the lake's deep bed is joined to the sea below −6 m, which decides whether W325 alone would mend the forest's view; and a source that states Schlick's form at the transmitted cosine. Settled since: the Fresnel equations from below are read at their source (section 3); the host's in-water test and the 16-byte row do run with `renderer.water.underwater` off, for the open sea's rule (2026-12-19); and the exposure holds across the surface (section 5).
