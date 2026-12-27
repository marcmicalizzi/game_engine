# White water and foam at the top tier: the research and the design (W139, 2026-11-16)

**Why this page exists.** The owner, shown the forest's streams and beaches on 2026-11-16: "the white
on the faster stream doesn't look realistic", and of foam everywhere, beaches included, "what we
have now would be fine on low graphics settings, but on max graphics (which to my knowledge is where
we test right now) it doesn't pass the realism grade". The forest session's needs 128, 139, 140,
144, 147 and 148 are the detail. This page is the research first and the design after it; **no
part of the top tier is built before it**, and the part that is built is listed at its end. The bar
is a photograph. Today's white (the Froude rule, W130's broken rule, the fall's strands, the swash's
foam line) is kept whole as the **low tier** ("The quality setting", below).

## What was read, and how far

| Source | What it gives | Read |
|---|---|---|
| Chanson (1996), *Air Bubble Entrainment in Free-Surface Turbulent Shear Flows*; Cummings & Chanson (1999) | entrainment where a jet plunges needs a speed of about a metre a second (0.73 to 1.58 m/s on three sizes of round jet, Chanson, Aoki and Hoque 2004; about 0.8 m/s for a rough plane jet and 3.5 for a very smooth one, Cummings and Chanson), and an open surface more ([flowing-water](flowing-water.md#aeration-white-water-from-the-critical-flow)); nappe flow on a stepped cascade strikes each step and is white past it | the 1999 and 2004 papers read 2026-12-24 as text on the author's own page; the 1996 book not opened; nappe flow as [steep-streams](steep-streams.md) cites it |
| Valle & Pasternack (2006), "Air concentrations of submerged and unsubmerged hydraulic jumps in a bedrock step-pool channel", *JGR* 111, F03016; Pasternack's field notes on the American River | natural jumps in a step-pool channel: air content skewed by the roller's submergence, varying by up to 20 % across a jump's width; the classical jump a poor analogue for surface air; air content in time over the whole 0 to 100 %, about 25 % on average | the abstract, read again 2026-12-24 on a reference database's record: it has the 20 % and **no mean**; the 0 to 100 % and the 25 % are the project's pages' alone, whose host refused the fetch that day |
| Smetana's roller, L = 6 (y2 − y1) (as `domain/channels`' hydraulics.h already gives it; Hager, Bremen & Kawagoshi 1990 for the roller's length) | the aerated roller of a jump is a few of its downstream depths long | the engine's own; Hager et al.'s abstract |
| Clift, Grace & Weber (1978), *Bubbles, Drops and Particles* | the terminal rise of a millimetre to a few millimetres air bubble in water is about 0.2 to 0.3 m/s | the book not opened; the range read 2026-12-24 in two papers that name it or Comolet (1979): Chanson, Aoki and Maruyama 2002 (*Coastal Eng.* 46, 139–157), about 0.2, and Chanson, Aoki and Hoque 2004, 0.25 to 0.3 for 0.5 to 5 mm; Falvey and Ervine (1988) take 0.25 |
| Craig, Ninham & Pashley (1993), "Effect of electrolytes on bubble coalescence", *Nature* 364 | salt above about 0.1 M stops bubbles coalescing; fresh water's bubbles merge and burst | recalled: why a stream's white clears in a metre or two and the sea's foam persists |
| Monahan & O'Muircheartaigh (1980), *J. Phys. Oceanogr.* 10, 2094 (as Andreas & Monahan 2000 cite it) | whitecap cover W = 3.84 × 10⁻⁶ U₁₀^3.41 (a fraction; U₁₀ in m/s), the sum of stage A (the active crests) and stage B (the decaying patches) | Andreas & Monahan (2000) and a conference summary |
| Callaghan, Deane & Stokes (2012), *JGR*; Callaghan (2024) | a whitecap's foam decays with e-folding times of 0.2 to 10.4 s an event, longer for larger patches | 2012's abstract (its university's copy refused the fetch, 2026-12-24); 2024 read as text that day (*JGR Oceans*, doi 10.1029/2023JC020193, CC BY 4.0): with 2012's field data, a whitecap's whole life about 2 to 20 s at sea, 1 to 5 s in filtered laboratory water and up to 10 with a surfactant |
| Koepke (1984), "Effective reflectance of oceanic whitecaps", *Applied Optics* 23, 1816; Frouin, Iacobellis & Deschamps (2001), *Geophys. Res. Lett.* 28, 1523 | dense fresh foam reflects at most about 55 % of visible light, isotropically; a whitecap's reflectance averaged over its life is about 22 %, because it thins as it ages; bubbles under the surface brighten the water's own colour | read 2026-12-24: Koepke's abstract and two tables on the publisher's page (the text is for subscribers), which have the 22 %, and a patch's effective 41 % at one second old and 16 % at ten; Frouin and others whole, as text, who credit the 55 % to earlier measurements. Dierssen (2019, *Front. Earth Sci.* 7, 14) calls it the maximum Koepke assumed |
| Battjes (1974), Galvin (1968): the surf similarity parameter | ξ₀ = tan β / √(H₀/L₀): spilling under 0.5, plunging 0.5 to 3.3, surging and collapsing over 3.3 (offshore; 0.4 and 2.0 at the breaker), from Galvin's tests on slopes of 1:5 to 1:20, the change gradual | Battjes read 2026-12-23 on the conference's site, pp. 469–470; Galvin not opened |
| Ihmsen, Akinci, Akinci & Teschner (2012), "Unified spray, foam and air bubbles for particle-based fluids", *The Visual Computer* | the graphics literature's split of white water into spray (in the air), foam (on the surface) and bubbles (under it), each with its own motion and life | the title page and the abstract |
| Vlachos (2010), Portal 2's flow maps; Gonzalez-Ochoa (2016), "Rendering rapids in Uncharted 4" (SIGGRAPH course) | games draw a river's foam as textures carried by a flow map, two phases cross-faded, and the white's place from a painted or simulated mask | the engine's own flow map is Vlachos's ([flowing-water](flowing-water.md)); the Uncharted talk from a summary |

**Not reached**: Koepke's and Callaghan's (2012) full texts; the decay time of stage B whitecaps as a
number from a paper (recalled as about 3.5 s, labelled so below; since 2026-12-22 from an abstract,
"Whitecaps and streaks, as built", which lists that row's own reading); Andreas's spume threshold (recalled
as about 9 m/s of wind at 10 m). A row that pins one of these numbers reads its source first.

## What white water is

**Air drawn into water, seen from above.** Water turns white where air is entrained faster than it
leaves: under a plunging jet (a nappe's foot, a step, a breaking lip), in a jump's roller, and where
fast shallow water piles against a stone. Entrainment needs energy: the surface's turbulence must
beat surface tension and gravity, which at a jet's impact is a speed of about a metre a second
(Cummings & Chanson; an open surface needs more, Falvey & Ervine 1988), and in a stream's reach-averaged terms a dissipation g S V over
about 0.02 m²/s³ (Ulseth et al. 2019's bubbly regime, as [steep-streams](steep-streams.md) has it).
Under that speed a step's water falls as glass and breaks nothing.

**It is a volume, not paint.** Bubbles of a millimetre scatter light and absorb almost none, so a
layer of bubbly water is white by multiple scattering, and how white is a matter of its optical
thickness. With a void fraction α of bubbles of radius r, the scattering coefficient is about
3α / 2r (each bubble's extinction twice its cross-section): at α = 0.1 and r = 1 mm, 150 per metre,
so a centimetre of it (optical thickness 1.5) is a translucent veil through which the bed shows and
5 cm (7.5) is opaque. The reflectance of a slab that scatters without absorbing, with an asymmetry g
(bubbles scatter forwards, g about 0.85), is in the two-stream approximation
R = τ(1 − g) / (2 + τ(1 − g)) (Kubelka–Munk with no absorption), and what it does not reflect it
passes on to the water and the bed under it. That is the edge every photograph shows: **thin white
is translucent and takes the colour of what is under it; thick white is opaque; and the brightest
fresh foam reflects about 55 %** (Koepke's assumed maximum), not the 80 to 100 % a white paint does. In shade it is
lit by the sky alone and reads grey-blue (the reel `dusk-rough-shorebreak`), and a thin film of foam
over water full of bubbles is turquoise: the bubbles under the surface lift the water's own colour
(Frouin et al.).

**It clears as fast as the bubbles rise.** A bubble of a few millimetres rises at about 0.25 m/s
(the table's secondary readings). Water carried at a speed V out of a plume d deep clears over about
L = V d / u_r: a step's plume 0.2 m deep at 1 m/s is clear in under a metre, a jump's 0.5 m roller
at 2 m/s in four. In fresh water the bubbles also merge and burst at the surface within a second
(Craig et al., recalled: no salt to stop coalescence; laboratory foam in fresh water took 2.54 s to fade
by e, against 3.85 s in salt: Monahan and Zietlow 1969, a secondary reading,
[water-state-grounding](water-state-grounding.md#the-foams-numbers)), so **a stream's white is
local**: a short white fall at each step, a band behind each stone and jump, streaked downstream and
gone within a metre or two, with dark clear water between even where the flow is supercritical (need 147; the reels
`step-pools-locked`, `boulder-step-pools`, `snowmelt-boulder-rapid`). Sea water keeps its foam:
a whitecap's patch decays over 0.2 to 10 s (Callaghan et al. 2012), and foam left on a beach lasts
until the film drains from under it.

**Where it stands and what moves.** A steady stream's white stands still: it is made at the same
step, stone and jump second after second, and what moves is its texture, carried through it at the
surface's speed. A sea's white is made where a wave breaks and is carried with the water after.

## The reels: shapes and sequences (never speeds)

No shot has a known playback rate or scale, so nothing is timed from them. What they fix is shape and
order. Looked at for this page: the forest session's `foam-engine-against-reels.jpg` (the engine
beside `foamy-swash`, `swash-coral-sand`, `step-pools-locked`, `boulder-step-pools`),
`step-pools-locked/slow.jpg`, `snowmelt-boulder-rapid/slow.jpg`, and the two `README.md` tables of
the second and third sets.

- **A steep stream** (`step-pools-locked`, `snowmelt-boulder-rapid`, `boulder-step-pools`,
  `low-ledge-drop`, `ledge-tongue`): a glassy dark tongue accelerating into each drop; a band of
  white **across** the flow at the drop's foot, brightest and most opaque there, lumpy, with fine
  streaks drawn out downstream; the band thins and tears into streaks and patches and the water is
  clear and dark (green or grey) again within a metre or two; dark wet stones stand in the white; a
  pillow (a smooth dome) over a sunk boulder breaking white just downstream; between frames the
  white's place holds while its texture streams through. In grey light the white is grey-blue, never
  paper white.
- **A beach** (`foamy-swash`, `swash-coral-sand`, `sunset-lace-shorebreak`,
  `afterglow-peeling-shorebreak`, `backwash-foam-spots`, `foam-spots-wet-sand`,
  `multi-bar-surf-mirror-band`): the lip whitens from its edge inward as air is drawn in; after a
  plunge a tumbling white band (bright clumps over a greyer base) runs up as a bore; the swash's
  white band **opens into a lace**: thin threads round larger dark cells, which stretch and tear as
  the sheet spreads and again on the backwash; several sheets overlap, each with its own scalloped
  front; separate few-centimetre spots stay on the sand while the film drains round them; a wet
  mirror band dries from its top edge.
- **Deep water after a break** (`foam-streaks-deep-water`): a blanket whose edge is round cells and
  holes, thin parallel streaks along the flow over black water thinning to dashes, turquoise where
  thin foam lies over aerated water.
- **Rock** (`cove-surge-drainage`, `surge-on-rock-shelf`): drainage as many white threads in the
  slab's grooves; foam marbled into swirls and loops over green water.

## What the engine draws today, and why it fails at the top tier

- **A stream** (water.md, "Shading"): the Froude rule (S96, S98: white from Froude 1 to most of the
  surface by 2, over a metre a second), W130's broken rule (a share of the surface by the sheet's
  slope, g S V and depth), the fall's strands (S108). Both stream rules are **a share of the whole
  surface by the section's numbers**, so at the owner's Manning's 0.04 (Froude 3) the Froude rule
  covers the whole ribbon (147): white is where the section is fast, not where air is drawn in; and
  it is drawn as a diffuse white surface of albedo 0.8 laid over the water by its share, opaque at
  90 %, with no thickness and no colour from under it.
- **A beach** (water.md, "The shore"): a foam line riding the swash front and short dashes: no lace,
  no bore, no spots left behind (148).
- **Open water**: no whitecaps, no spray.

## The design

### Streams first: white where the air goes in, gone where it comes out

**1. Sources from the solve** (CPU, at the mesh's build, deterministic like everything else there;
every input a station's own solved quantity, so an authored line gets it from its levels and speeds
and nothing names a scene or a generator):

| Source | Where | Strength |
|---|---|---|
| A fall's foot | the foot station of a lip-to-foot pair | the jet's speed √(2 g h) over the inception band 0.8 to 1.2 m/s; the plume's depth the smaller of the foot's depth and the jet's penetration |
| A jump | the head-to-foot pair (Froude falls through 1) | the roller, from the head over 6 (y₂ − y₁) |
| A step-pool or cascade reach | the reach over 3 % (Montgomery & Buffington), where the solve writes no steps yet | bands across the flow at the step spacing the literature gives (one to four widths on a step-pool reach, under a width on a cascade; Chin 1999's H/L of one to two slopes), placed from the plan (a station's distance along the line, seeded), each a source as a fall of H = S L |
| A stone in fast shallow water | a supercritical reach (Froude over 1) at small relative submergence | spots behind the stones the bed would have, hashed on the world's lattice; **not** the whole reach |

**2. The white carried and cleared downstream**: a(x) = Σ sources × e^(−(x − xₛ)/L) along the line,
L = V d / u_r with u_r = 0.25 m/s (as above), so each source's white is a band a metre
or two long that fades: the stream between steps is dark water (need 147), and a supercritical
reach at Froude 3 is white only behind its stones and at its steps.

**3. Where it lives.** It is a field over the sheet, steady in the channel's frame (a steady stream's
white stands still). Tonight's leg carries the solve's numbers on the vertices (the section's Froude
number rides on UV.y: [steep-streams](steep-streams.md#the-whites-inputs-per-vertex)); the field
proper belongs **beside the depth map**: a second map at the depth map's 0.25 m texel (RG8: the
aeration and the plume's thickness), built in the same pass over the same texels
(`build_channel_depth_map`) and sampled bilinearly by the resolve, so it costs one fetch, has no
triangle in it, and is zero on every texel the depth map calls dry. Its upload is `gpu_scene.cpp`'s
(closed tonight), so it is the next leg's first step. Nothing is simulated per frame: the solve is
steady, and a simulation would only rediscover it.

**4. The structure at the pixel**, from the field's aeration A and the surface's speed: (a) at a
source, a lumpy band across the flow (noise of the plume's scale, a few decimetres, held in the
channel's frame); (b) downstream of it streaks drawn out along the flow by the distance the surface
travels in the bubbles' life, thinning to dashes as A falls (`foam-streaks-deep-water`); (c) the
threshold of the pattern falls as A rises, so dense white is a mass with holes and thin white is
threads; (d) the texture carried at the surface's speed through the standing field by the flow map
the channel already has.

**5. Lit as an aerated volume.** The white's optical thickness τ = A × (the plume's thickness) ×
3α/2r; its reflectance R(τ) from the two-stream formula above with g = 0.85, its single-scattering
albedo below 1 by a little (fresh foam 55 %); what it does not reflect passes to the water and the
bed, which the tier's own path has already shaded: colour = R × white_lit + (1 − R) × water. The
white is lit by the sun through the same shadow query (a soft wrap: multiple scattering lights it
past the terminator) and by the sky's ambient light, so in shade it is the sky's grey-blue; the
surface over it keeps its rough specular glint. Bubbles under a thin white lift the water's own
colour toward turquoise (the volume's single-scattering albedo up by A).

**6. Spray and mist** at a fall over about a metre and at a plunge: billboards in the air are the
first thing a budget cuts and are not in this leg; noted under the rows left.

### Beaches next (designed, not built tonight)

- **The breaker's type from the body's own wave** (its swash record's height, period and foreshore
  slope): the surf similarity ξ₀ (Battjes 1974): spilling white over the front face as a band
  (ξ₀ < 0.5), a plunging lip and an impact band (0.5 to 3.3), a surge with almost no white (over 3.3;
  the reel `sunset-backwash-sheet`).
- **The swash's foam as a net of cells**: a cellular pattern (a Voronoi of seeds fixed on the
  sand's lattice, hashed per swash cycle) whose borders are the threads; the cells open as the sheet
  spreads (the run-up's own strain, which the swash's analytic phase gives), so the band opens into
  lace and tears on the backwash, stretched along the downslope flow; spots where the film has
  drained stay put and fade over the drain time the record already carries (`drain_s`).
- **Whitecaps** on open water at Monahan & O'Muircheartaigh's cover W(U₁₀) = 3.84 × 10⁻⁶ U₁₀^3.41
  (1 % at 10 m/s, 0.1 % at 5), stage A on the crests the spectrum makes steepest (where the
  surface's Jacobian falls lowest, as the ocean literature does since Tessendorf), stage B patches
  carried with the water and decaying with an e-folding time of a few seconds (recalled about
  3.5 s; Callaghan et al.'s events 0.2 to 10.4 s).
- **A gale must read as a gale** (the wind row's pictures at 20 m/s, about 3 m of sea at 6.6 s,
  2026-11-16: no crest breaks, no whitecaps, no streaks, no spindrift, so a gale reads as a moderate
  breeze, and the swash floods the beach as one flat white sheet). What the sea looks like by wind
  is the Beaufort scale's own description (WMO): whitecaps begin at force 3 to 4 (about 4 to 7 m/s),
  are everywhere at force 6 (11 to 14 m/s) with some spray; at force 7 (14 to 17 m/s) foam from
  breaking waves is **blown in streaks along the wind**; at force 8 (17 to 21 m/s) crests break
  into **spindrift** and the streaks are well marked; past it dense streaks and spray cut the
  visibility. So the top tier draws, from the wind speed U and the sea's height: whitecap cover
  W(U) as above (3.84 × 10⁻⁶ U^3.41: 1 % at 10 m/s, 5 % at 16, 10 % at 20, capped where the
  literature's data end); **streaks along the wind** over about 10 m/s (stage B foam drawn out
  along the wind's direction, their share rising to dense bands by 20 m/s); **spindrift**, spray
  torn off the breaking crests and carried downwind over about 17 m/s; and on the shore, **a bore
  with a lace of foam behind it at any wave height**: the breaker's white is a band at the bore's
  front, opening behind it into the lace above, so a 3 m sea is a taller, faster, wider bore and
  more lace, **never a flat white sheet**.
- **The wind, read in one place.** Today's wind for a body is resolved once, at the scene's load, in
  `systems/renderer/src/scene_water.cpp` (`read_scene_water`'s `water.wind_m_s`: an open body
  takes the scene's wind, a closed one its own `wind_m_s`). The top tier's whitecap cover and spray
  read that value and nothing else; when the wind provider the other coordinator is building
  (`wind(place, time)`) lands, that one line is where it plugs in. (`gpu_scene.cpp`'s
  `swash_numbers` re-derives the same value for the swash; the next leg makes it read the same
  field.) **Where the two branches meet** (the wind row, `b67-W136`, handed back 2026-11-16 at
  f8dedacc): its `gfx::sea_state(desc, t, fetch)` (domain/gfx/wind.h) gives `wind_m_s`,
  `sea_height_m` and the swell, `gfx::wind_gust` the gusts, the scene's wind is
  `SceneData::wind` (a scene names it under `Sky.wind`; by hand `renderer.wind.speed_m_s` and
  `renderer.wind.to_deg`) and a body's on the GPU side `GpuScene::water_wind_frame`. When this
  row is stacked on it, the one line above becomes a read of `sea_state(...)` for the body (its
  `wind_m_s` for the whitecaps', the streaks' and the spindrift's speed, its `sea_height_m` for the
  breaker's type and the bore), and the GPU's whitecap pass reads the body's
  `water_wind_frame`; nothing else in the white reads a wind. Its test scene for the gale is
  `content/test-scenes/beach-wind` (on that branch). **Since then** (the other coordinator,
  2026-11-17; all on `b67-W136`, not merged on `b67-streams`): beside `gfx::sea_state` the wind row
  offers `gfx::sea_breaking_probability(state)`, `gfx::surf_similarity` and `breaker_type`, a swell a
  scene names under `Sky.swell`, and a scene `content/test-scenes/beach-swell`. Under a 4 m swell
  there, the first thing objected to is the swash's and the breaker's flat white sheets: the
  stacked leg's breaker by type and its lace are the first work on that scene, before the
  whitecaps. **As merged for batch 67's gate** (both rows on one tip): the shore record's height
  and period still come from `water_swash_numbers` at the load, which reads the scene's wind and
  swell train (W136); a body's surface is rewritten from `sea_state` as the sea moves by
  `water_wind_frame` (`scene_wind.cpp`), so `water_white_sea_of` already follows the wind's sea.
  The whitecaps and streaks read the wind each table is drawn for (2026-12-22, off; "Whitecaps and
  streaks, as built", below, whose numbers replace this section's); spindrift's read is not built.

### Cost, against the frame

The top tier adds at a stream pixel one bilinear fetch of the white field, about twelve noise
evaluations for the band and the streaks (W130's broken rule already spends ten), and the two-stream
reflectance (a few ALU); a pixel with no white pays the fetch alone. W130 measured its ten fetches
inside the runs' 0.3 ms spread of the resolve at 3840 × 2160 native, traced shadows, reconstruction
off (4.66 to 4.97 ms before, 4.78 to 4.79 after, machine not quiet). The top tier's target: **at most
0.5 ms more resolve at 3840 × 2160 native with traced shadows** on a frame where channels fill a
third of the picture, and nothing on a frame with no white. Spray, when it comes, is particles and
is measured on its own.

### The quality setting

**Today's white is the low tier and stays whole**: the tunable `renderer.water.white_tier`
(`low` or `high`, default `high`) reaches the resolve as one bit of the water's flags, and `low`
draws exactly the white W130 drew (with the three faults below mended in both, since they are
faults and not a tier). A scene, an asset or a hand-authored channel needs nothing new for either
tier; a scene with no water pays nothing.

## What this leg built (2026-11-16 night)

- **The three faults of last night's white** ([steep-streams](steep-streams.md#the-whites-inputs-per-vertex)):
  the section's Froude number per vertex (no white triangle on still water, no facet at a
  triangle's edge), the slope from the vertex normals, and no white on a film.
- **The streams' top tier, first cut** (`water_channel_white_top`; [water](../subsystems/water.md#shading),
  "Two tiers of white"): the steps' bands standing in the channel's frame and clearing at the
  bubbles' rise, the stones' wakes in fast shallow water, a carried texture, and the two-stream
  slab's reflectance over the water under it; the tier switch `renderer.water.white_tier`. What it
  stands in for, and where it falls short of the design: the steps are placed by the phase (one
  every 2 s of travel, so their spacing in metres is the speed's, a metre at 0.5 m/s and four at
  2 m/s) and not by the solve, which writes no steps yet (steep-streams.md, "The step-pool form,
  solved or drawn"); a fall's foot has no source of its own (the nappe's strands end at it); the
  stones are noise, not the bed's clasts; the field is computed per pixel from the vertices' numbers,
  not built beside the depth map.
- **Not built**: the white field beside the depth map (it needs `gpu_scene.cpp`, closed tonight),
  beaches (the breaker's type, the swash's lace, spots left on the sand), whitecaps, spray and mist.

## The second leg (2026-11-16 night)

### The cost

The resolve at 3840 × 2160 native, traced shadows, reconstruction off, on the torrent judging scene
(`engine-view --benchmark`, a held camera, 240 warm-up frames and three repeats of 60, the tier by
`--tunable renderer.water.white_tier`), runs alternated. **The machine was not quiet**: other
agents' builds held the CPU at 54 to 98 %, and other rows' renderer tests held the GPU lock around
every run (the harness's `machine_state`, in each run's summary line).

| Camera, build | tier 0 | tier 1 | tier 0 | tier 1 |
|---|---|---|---|---|
| a-up (the stream ~8 % of the frame), first cut d274eb9e | 4.789 | 7.466 (the GPU at 100 % from another process by its end) | 4.725 | 4.678 |
| e-close (the stream about a quarter of the frame), second cut 96eeb549 | 5.255 | 7.626 (the GPU at 99 to 100 % from another process throughout) | 5.256 | 5.534 |

Milliseconds of the resolve, medians over the path's frames (`cost.ps1` in the row's scratch; the
runs' summaries beside it). The two tier-1 runs that met another process on the GPU are outliers
of the machine, not of the shader: their p95 (8.2 and 9.9 ms) is twice their neighbours'. **The top
tier costs about 0.28 ms of resolve at 3840 × 2160 native on a frame a quarter stream** (5.534 against
5.255 and 5.256, whose spread is 0.001 ms), against the design's 0.5 ms; on the far camera, where
the stream is 8 % of the frame, nothing measurable. Where it goes: about seventeen gradient-noise
evaluations at a white pixel (the front's three octaves, the reach's variation, a lip's noise for
each band that reaches the pixel, the mass's four and the threads' six), and nothing at a pixel
whose bands and stones give no air, which returns before the texture. The second cut's constants
(96eeb549 to its successor) change no evaluation.

### The streams' white to the photograph

What the coordinator saw against a photograph of a small cascade, worst first, and what this leg
did about each:

- **Every band had the same scalloped, hard-edged front at an even spacing.** Two causes. The band
  was drawn per cell of the phase, so where the cell changed the band's place and strength jumped:
  a line across the flow at every cell's edge. And the front was one octave of noise at 0.6 m with
  the white starting whole at it. Now each pixel sums the three bands whose white can reach it
  (none ends at a line); a band's place in its cell (0 to 0.8 of it), strength (0.2 to 1) and
  drop (0.5 to 1.5 of the reach's) are drawn per band, so the spacing runs from a fifth of the
  mean to nearly twice it; the place a band strikes is moved along the flow by noise at 2.5 m (the
  lip is not straight), 30 cm (the boils) and 7 cm (the bubbles' clusters), and the white rises
  over 5 cm of travel; a slow variation over 7 m breaks the phase's 8 s repeat.
- **The white was flat**: the mass now stands up to 3 cm proud where it is thick, by the normal
  (the white's own, so its lumps are lit and shaded, with a wrap of 0.35 past the terminator for
  the light the bubbles scatter round, and the surface's, so the lumps glint), and its hollows are
  shaded down to 0.78.
- **No stone stands in it or parts it.** A lip's strength now varies along it, read where the
  pixel's water crossed the lip, so the white comes off a step as tongues with glassy water
  between, which is what a stone in a lip does to it. The bed's own clasts are not read: they are
  placed with the plan (`domain/channels`' `place_pieces`), which the water's generator does not
  read. What reads them is the white field below.
- **It thins to threads**: the zero lines of a pattern smeared along the flow (two taps, farther
  apart the older the white), kept only where they run along the flow, are what is left as the
  mass's threshold rises, so a band ends in lace and single streaks drawn out by the current. (The
  third cut's threads were the ridges of the smeared pattern everywhere, and drew loops like wire.)
- **The bands sit on a smooth plane**: the bed's steps are row W132's. **Where a band stands**: from
  the travel time, because the description carries no steps (`scene_gen/water_channel.h`'s flags
  name a fall's lip and foot and a jump's head and foot, nothing else). When W132 writes steps, the
  white takes each step's place and height from its station and the travel-time bands are what a
  reach with none keeps.

### What still fails against a photograph

Judged on the torrent (cameras `a-up` and `e-close`, 14:00, traced shadows; the row's scratch
`captures\before-day`, `v4-high`, `v2-low`) and on main's beach from eye level and from 30 m with
its 8 m/s wind and at 20 m/s (`beach-v4`, `gale-v4` against `beach-before`, `gale-low`), against
the reels' shapes:

- **Streams**: the white is now patches of lumpy foam across the flow at each band with clear water
  between and threads drawn out behind, which is the reels' order; but it still reads as foam lying
  on the water rather than water churning white: no boil lifts the surface, the relief is a normal
  and not a height (its silhouette against the light is flat), and nothing of the white is above
  the sheet where a step's jet strikes. The bands still stand on a smooth plane (W132), and no stone
  stands in them (the clasts are not read).
- **Beaches**: the bores are a white band at the crest opening into lace and the swash a thin bright
  front with lace and spots behind, never a sheet, at 1.1 m and at the gale's height; but the foam
  is flat-lit grey (no relief, no translucency to the water under it, as the streams' now have), the
  crest's band is a straight line along the crest where a photograph's breaks along it in sections,
  and a 20 m/s sea has no whitecaps or streaks offshore (drafted since, off: "Whitecaps and streaks,
  as built", below).
### The white field: the depth map's two spare channels

The design's field "beside the depth map" needs no new image: the depth map is uploaded as RGBA8
with red and green the 16-bit depth and **blue and alpha unused** (`gpu_scene.cpp`'s
`upload_water_depth`, which writes 0 and 255 there). So the field is two bytes a texel of the map
that already exists: blue the aeration A (the sum of the sources upstream with their clearing,
e^(−t u_r / d)), alpha the plume's thickness. The CPU side is `build_channel_depth_map`
(`systems/water/src/channel.cpp`), which already visits every texel at the place on the line it
stands for (`channel_at`): the sources are the description's fall feet and jump heads (flags) and,
once W132 writes them, its steps; the stones are the bed's clasts, which the generator would read
from the plan's pieces (`place_pieces`' log, `domain/channels`) — the one part that needs the
generator to read more than the channel's description. The map's file format (`DepthMap`,
`k_depth_map_version`) takes a byte plane; the upload is two lines in that lambda; the shader reads
`t.b` and `t.a` in the one fetch it already makes. Not built tonight: `gpu_scene.cpp` was closed to
other rows, and it is the next leg's first step (roadmap W139's "Not done").

### Beaches: the first piece

On main's beach (1.1 m at 4.7 s, a 1:30 shore) from above, the bores' foam lay as flat grey slabs
with straight edges along the crest lines, and the swash's foam as flat bands; on the wind row's
gale (3 m) the swash flooded the beach as one white sheet. One cause: the lace's density is
`water_foam_amount` = H / 0.5 m, whole from half a metre, and at a density of 1 the threshold
covers every texel of the pattern. The top tier now (`water_uprush_foam_top`; the bore's foam in
`water_bore_foam` with the tier):

- **the bore's front is a band** `0.35 H` wide (6 to 70 cm), densest at the front and ragged along
  the shore at its own scale and four times it, opening behind into
- **the lace, capped at a density of 0.7** (`k_beach_lace_max`), so its cells stay open whatever
  the sea: threads round dark cells, thinning as the sheet's bubbles burst;
- **spots stranded on the sand** where the backwash has bared it: the peaks of a 5 cm pattern,
  fewer and smaller as they age, fading over 2.5 times the foam's decay (the reels
  `backwash-foam-spots`, `foam-spots-wet-sand`);
- the bores' foam on the water: the bore's own white for a fifth of a period behind its crest (a tumbling band), then the lace capped the same way; the roller's front ragged along the crest.

Every height and period the beach's white reads, at both tiers, comes through **`water_white_sea`** (water.slang; `water_white_sea_of` for the bores' foam, which has the body's surface record in hand), which reads the
shore record (`WaterShore::height_m`, `period_s`) that `gpu_scene.cpp`'s `water_swash_numbers`
fills from the body's wind and fetch. Not built: the breaker's type by the surf similarity as a
picture of its own (today's `water_foam_strength` already turns a surging wave's foam off), the
lace's cells stretched by the sheet's spreading, and several sheets' fronts overlapping as separate
scallops.

**W157 (2026-11-21): the lace is a lace, drawn out along the run-up, and a crest breaks from its
highest point.** W152's islands (`water_foam_mass`) at the wave's cell drew the swash as a
camouflage mottle of one size from the bore to the berm (the forest's need 168): the shore's foam
is now `water_lace`, the zero line of a gradient noise smoothed along the run-up (the surf's along
the waves' way), beaded threads round open cells of 15 cm on the sheet and of the wave's raft cell
behind a bore, patchy over three cells, closing to white at the bore's front, carried up the slope
and back with the sheet — the "cells stretched by the sheet's spreading" above, built. And a
crest's height now varies along it (short-crested: `water_crest_height`), so a breaking stretch
starts at a point and ends where the crest is lower, thinning there, where it ended on the straight
line the two trains' crests meet on. Both in [water.md](../subsystems/water.md#the-foams-pattern).

**W157-2 (2026-11-22): the sheet on the sand is wet sand with foam on it, not a pale plate.** Seen
from 24 m, W157's 15 cm lace was under a pixel and its mean cover, high and the same over the whole
sheet, drew the band between the still waterline and the run-up's front as one milky tone; the
surf's lace and the sheet's met on the still waterline as a ruled seam; and one octave drew holes of
one size. The numbers chosen: the foam a front laid covers (t1 / t)^(2/3) of what it did as the
sheet stretches (Ritter's dam break, whose velocity gradient is 2 / (3 t), carried to a slope by
Shen and Meyer 1963: not opened, but read 2026-12-24 as Hu, Li, He, Pähtz and Yue 2015, *Coastal
Eng.* 96, 27–37, arXiv 1412.7711, §3.2.1, restate it, for a plane beach without friction; the 2/3 power is
*derived* from it. A limit: Hogg, Baldock and Pritchard 2011, *J. Fluid Mech.* 666, 521–553, read the same day,
report that the related form of Peregrine and Williams 2001, itself not opened, gives less depth than was
measured), from a collapse
`k_swash_spread_t0` = 0.03 of a period; lines of foam 9 to 27 cm wide, broken by a 3 m field, on the zero line of a 1.5 m field
drawn out along the run, the density a quarter between and 1.75 times on them; the lace's cell 0.1 m + 1.5 times the
depth, to the raft's 0.6 H; three octaves a factor of two apart, the finer at 0.35; the surf's and
the sheet's foams cross-faded over 1.5 m of slope either side of the line — all the engine's
choices, from the reels' shapes, none from a measured foam cover or cell size. Built in
[water.md](../subsystems/water.md#the-foams-pattern).

### Whitecaps and streaks, as built

Roadmap W133, built 2026-12-23 and not yet drawn on a card or looked at; what the engine does is
[water's](../subsystems/water.md#whitecaps-and-wind-streaks), and this is why its numbers are what
they are. Behind `renderer.water.whitecaps`, off.

**How far the sources were read** (2026-12-22). None of the classic papers was reached in its own
text; each number below says where it was read: *(as X)*, quoted by a paper X read in full, or
*(abstract)*. Such a number is marked `SOURCE-OWED` in `gfx/water_whitecaps.h`.

**The cover** is the law of Callaghan, de Leeuw, Cohen and O'Dowd (2008, *Geophys. Res. Lett.* 35,
doi:10.1029/2008GL036165; as Albert et al. 2016, *Atmos. Chem. Phys.* 16, 13725), from photographs of
the north-east Atlantic: in percent, 3.18 × 10⁻³ (U₁₀ − 3.70)³ for 3.70 to 11.25 m/s and
4.82 × 10⁻⁴ (U₁₀ + 1.98)³ for 9.25 to 23.09. The engine takes the lesser of the two, which passes
from the first to the second where they cross, at 10.19 m/s, and holds the cover past 23.09.

| U₁₀, m/s | this law | 3.84 × 10⁻⁶ U₁₀^3.41 | Salisbury et al. 2013, 37 GHz | Albert et al. 2016, 37 GHz |
|---:|---:|---:|---:|---:|
| 5 | 0.007 % | 0.09 % | 0.51 % | 0.50 % |
| 7 | 0.11 % | 0.29 % | 0.88 % | 0.83 % |
| 12 | 1.3 % | 1.8 % | 2.1 % | 2.1 % |
| 15 | 2.4 % | 3.9 % | 2.9 % | 3.0 % |
| 20 | 5.1 % | 10.5 % | 4.7 % | 5.1 % |

Monahan and O'Muircheartaigh's power law, which the design above names, was the first draft's. Its
data are mostly at and under 12 m/s and end at 17, in water of 17 to 31 °C (as Albert et al.), so its
10.5 % at 20 m/s is an extension of the fit and twice what photographs and radiometers each find
there. Under 7 m/s the radiometers' figures are the high ones: they count old foam a photograph does
not show. Studies differ by up to ten times at one wind (Albert et al.), and over 9.25 m/s the cover
is higher under a falling wind than a rising one (Callaghan et al., abstract), which is not drawn.
**The first whitecaps** come with the law, at its 3.70 m/s: others have about 3 (Albert et al.), 4.5
(Bell et al. 2017, *Atmos. Chem. Phys.* 17, 9019) and force 3's scattered ones, 3.6 to 5.1.

**Why a law of the wind and not the state** ([ADR-0080](../adr/0080-water-carries-a-state.md),
decision 6, has a live body's foam made by the energy its flow loses). The open sea has no
state: no grid of the engine's holds a sea. In a sea that has stopped growing, what breaking takes
out is what the wind puts in ([foam as a consequence](water-state-grounding.md#5-foam-as-a-consequence)), so cover by
wind is that same balance in the mean, and the two never draw one pixel.

**Where the white stands.** The table is a sum of Gerstner waves, `x + Σ q sin θ`; its Jacobian is
1 − Σ s·c to first order, s a wave's steepness and c its carrier, the sum `WaterSum::lift` already
made. The share of the sea above a value of that sum comes from its moments. Each carrier has
variance ½ under its envelope and fourth cumulant −0.124 (the lattice noise's moments worked through
its smoothstep, the envelope's two parts sharing one set of weights: taken as independent they give
−0.146), so for steepnesses s the sum has σ² = ½Σs² and excess kurtosis −0.497 Σs⁴ / (Σs²)²,
and Cornish and Fisher's first correction gives the threshold for an area a:
σ (z + (z³ − 3z) κ/24), z the normal's upper a-quantile. The count that holds it is
`whitecap_tests.cpp`'s. The sum is taken at a grain of a sixteenth of the peak's length, which drops the
waves under an eighth of it: a breaking crest is metres across.

**Two stages.** A tenth of the cover is the crest folding now (stage A) and the rest the foam left
behind (stage B). The law gives their sum; the share is an active cover of 2.92 × 10⁻⁷ U₁₀^3.204
(Monahan, Wilson and Woolf 1988 or Monahan and O'Muircheartaigh 1986, as Dulov, Skiba and Kubryakov
2023, *Remote Sens.* 15, 2222, who name the two together) over it, 13 % at 7 m/s, 6 at 12 and 8 at
20. Left foam lives 8 s, in under its crest over the first second and out over the last quarter, its
lace thinning by e in 7 s, which makes its white fall by e in about 3.4 s: inside the 1.4 to 4.8 s of Callaghan, Deane, Stokes and Ward (2012, *J. Geophys. Res.* 117,
C09015, abstract; single events 0.2 to 10.4 s). A fifth to a quarter of a whitecap's 5.3 s is its
growth (Callaghan 2013, abstract), the second's birth here. That is the short end: Monahan and Callaghan's
conference abstract of 2015 (read 2026-12-24) has growth take from a fifth of the decay to as long as it.

**How white.** The laws count the water that looks white, old foam with new, so the patches cover the
law's share and are as white as their age leaves them: 0.29 of fresh foam in the mean over a life, and
with the crests 0.36, which times fresh foam's 55 % is a reflectance of 20 % over the cover. Koepke's
22 % (1984, *Appl. Opt.* 23, 1816, abstract; about 11 either way, Frouin and Iacobellis) is the same
quantity and small for the same reason. Nothing was fitted to it: it is the check. Dierssen (2019,
*Front. Earth Sci.* 7, 14) gives thick active foam about 50 % and thin about 18. The other reading,
fresh foam's white over the whole cover, is `renderer.water.whitecaps_fresh`, off: 2.7 times as white
from afar, kept so that the two can be looked at side by side.

**The earlier times.** No history is kept, so left foam is the fold as it stood `age` seconds ago,
at the place the drift brought it from. Two lattices of 24 m cells, the second's over the first's
corners, each cell with a phase of its own in the 8 s: a single lag would move every patch at the
waves' own speed, and a single phase would have the sea blink. What this gives up: a cell shows what
broke at its own moment, so a crest seen breaking between moments leaves nothing behind it.

**The drift** is 3 % of the wind, what slicks of oil do (Stolzenbach et al. 1977 and Rasmussen 1985, as
Wagner et al. 2022, arXiv:2201.12688); foam's own was not found. At 20 m/s a patch goes under 5 m.

**The streaks** come in from 13 m/s and are whole at 22. The Beaufort scale has foam *begin* to blow in
streaks at force 7, 14.4 to 17.0 m/s, and lie in dense ones at force 9, 21.1 to 24.2 (the Hong Kong
Observatory's table); 13 is the first streaks' wind in Wang et al. (2018, *Sensors* 18, 3306), from
another paper. They lie **two thirds of the sea's dominant wavelength apart**, the spacing Smith (1992,
*J. Geophys. Res.* 97, abstract, read again 2026-12-24) saw rows form at, 16 m under a 13 m/s wind. That
is the spacing **at the start**: the same abstract has it grow by about 40 m an hour for the next hour, and
Smith (1998, *J. Geophys. Res.* 103, 12649, read as text that day) has it settle at 2 to 2.5 depths of the
mixed layer. Two thirds held for good is the engine's choice: over 60 km that is 32 m at
12 m/s and 46 at 20, inside what others report (20 m at 14 m/s, Weller et al. 1985, as Stewart's
textbook; two to three times the depth of the mixed water or the bed, Thorpe 2004, as Kempema and
Dethleff 2006; three to six in a shallow sea, Gargett and Wells 2007, abstract). The length is taken to
the nearest power of √2, because a pattern scaled by a growing sea's wavelength would sweep over the
water as the sea grew. The spacing does not read the depth: an open body's water runs on past its map
to a bottom nobody named, and one number serves the whole of it.

They move the left foam by a half either way of its mean and leave the mean. A half is the engine's
choice until a picture is judged, and lower than the eye may expect for this reason: the cells that
gather foam into rows move water at a tenth of a metre a second or so (Weller et al.), so foam that
lives a few seconds is not carried far towards a row 30 m off, and what lies in real rows is mostly older
foam than this. A patch is three times as long at the end of its life; no source was found for that. Not
drawn: the rows' 10 to 20° to the right of the wind in the northern hemisphere (Gargett and Wells), and
the quarter of an hour they take to form after a wind rises (Smith).

**Not chosen**: `gfx::sea_breaking_probability` (`wind.h`, W136), the share of dominant waves that
break by the sea's own steepness. It follows a growing sea where the law follows the wind alone, but
it counts waves and not area, and the way from one to the other is a paper not read.

**A lake** shows none yet, and a large one should show some: photographs of Superior, Huron and Erie
have far less cover than the ocean at the same wind, beginning abruptly between 7 and 8 m/s (Monahan
1969, *J. Atmos. Sci.* 26, 1026, abstract). What a lake would take: the cover by Zhao and Toba's number
u*² / (ν ω_p), nothing under 1,000 of it and 3.88 × 10⁻⁵ R^1.09 percent over (2001, *J. Oceanogr.* 57,
603, as Wang et al. 2018), which the fetch enters by the peak ω_p, times 0.65 for fresh water, whose foam
decays that much sooner (Harb and Foroutan 2022, *Atmos. Chem. Phys.* 22, 11759, in a tank). By that
12 m/s over 5 km of fresh water is 0.3 %. Whether total foam rises or falls with fetch at one wind is
not settled between studies (Dulov et al.), and no source gives cover by depth outside the surf.

**Sources to read in full before a default turns on**: Callaghan et al. 2008 and 2012, Zhao and Toba
2001, Smith 1992, Leibovich 1983 and Thorpe 2004 (*Annu. Rev. Fluid Mech.* 15 and 36), Koepke 1984.

**Spindrift** is spray, particles: a row of its own, measured on its own, and not built.
