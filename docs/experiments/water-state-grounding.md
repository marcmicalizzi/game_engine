# Water with a state: what is published about water that moves (W173, stage 0)

(2026-11-24, roadmap W173, stage 0; pages only, nothing built or run.) The owner, after walking v59: the
sea's white caps are "a flat animation on top of the water", not a consequence of a wave breaking; a
stream's source placed in the map should fill down, a dam should fill the area until it overflows, the
ground under moving water should absorb until it saturates "so long streams don't just dry up
suddenly", and white water should be "a consequence of turbulent water as opposed to a texture to be
drawn overtop of the water, the same on streams and on waves"; the first step is "getting the elements
of simulating it right, then cutting it down for performance and shortcuts". This page is what that
design will be made from: for each subject the published models, what each computes, its constants
with their ranges and units, what it is known to get wrong, and what a real-time implementation of it
has been reported to cost. The design is the next stage's. **Section 7 is a reading for that design and
is kept apart from the sources**; nothing in it is a decision.

What the engine has today, which this page does not repeat: the steady channel solve and its sources
([stream-profile](stream-profile.md), [channels](../subsystems/channels.md#the-profile)), the plan's
lakes and their balance ([channels](../subsystems/channels.md#hollows)), the shore's models — McCowan,
Miche, Battjes, Battjes and Janssen, Longuet-Higgins and Stewart, Shen and Meyer, Stockdon —
([shore-mechanics](shore-mechanics.md#breaking)), the wet sand's drain ([shore](shore.md#how-long-the-sand-stays-wet)),
white water's physics, the whitecap cover against the wind and the foam's decay
([white-water](white-water.md#what-white-water-is)), steep streams ([steep-streams](steep-streams.md)),
falls ([waterfalls](waterfalls.md)) and the open sea's spectrum ([ocean-surface](ocean-surface.md)). Where
this page needs one of those it links it, and the reading said there stands.

## How the sources were read

One pass over the web on the evening of 2026-11-24, through the fetch and search tools only. **No PDF
was read**: every PDF the fetch reached came back as compressed bytes it could not turn into text (Mei
et al.'s, Štava et al.'s, Jákó's and Chentanez and Müller's papers among them), so a paper is read here
only where an HTML page carries it — an abstract page, an arXiv rendering, a manual, an encyclopaedia
article, a patent, a project page. Each source in [the list](#the-sources-and-how-far-each-was-read)
says which of four it is: **read** (the page itself, whole for what is taken), **abstract** (the
abstract or a project page, and nothing past it), **secondary** (a page that quotes or restates the
source), and **search summary only**, which is **not read**: a figure that came only from a search
engine's summary is named as such where it appears and is never used as a constant. A number derived on
this page from read numbers is marked *derived*, with the arithmetic beside it.

**A second pass** (2026-11-25, roadmap W176) went to two sources the first had read only through
others. The HEC-RAS manuals were reached at the source: the 2D User's Manual's pages read, the
Hydraulic Reference Manual's 2D chapter read for its text only, its equations not reaching the fetch as
text (§1). Rawls, Brakensiek and Miller (1983) was **not** reached as text: its only copy found is a
scanned PDF, which did not parse; so the table of §3 is still secondary, now set against two secondary
copies and corrected where they disagree. [Section 8](#8-the-check-that-ties-a-simulated-lake-to-the-steady-solve-w176)
is the check that ties a simulated lake's level to the steady solve's.
(2026-12-23, T451: what these passes took from an encyclopaedia is cited again from its primary source,
PDFs read as text among them; the list's rows of that date say which.)

## What has no state today

Every water the engine draws is a function of the clock and of fields built once at load. A channel is
the steady solve's level, wet reach, speed and Froude number at its stations
([water](../subsystems/water.md#channels)): nothing fills, nothing drains, and a discharge that changes
is a new cook. A body is a level over a flooded hollow, still or lifted by a wave train whose height,
breaking and setup are a load-time energy-flux field ([water](../subsystems/water.md#the-surf)). The
foam at a shore is a sum over the last waves of a periodic train
([water](../subsystems/water.md#the-swash)), the swash a ballistic closed form, the wet sand's age a
closed form of the train's group; a stream's white is the solve's Froude number and slope read per pixel.
So the four things the owner asks for are each missing for the same reason: **there is no depth or
velocity that anything can change**, no ground store that fills, and no record of where energy was lost.

## 1. Depth and velocity over terrain

### The shallow-water equations

The depth-averaged equations of an incompressible layer under gravity over a bed z(x, y) (the textbook
form, written here from memory and not from a source read tonight; the solvers below each state theirs): mass,
∂h/∂t + ∇·(h**u**) = r − i (rain, a source, less what infiltrates), and momentum,
∂(h**u**)/∂t + ∇·(h**u**⊗**u**) + ∇(g h²/2) = −g h ∇z − **τ**_b/ρ, with a bed friction that open-channel
work takes from Manning, **τ**_b/ρ = g n² |**u**| **u** / h^(1/3) (n the bed's Manning coefficient,
s m^(−1/3); the engine's channels read 0.03 to 0.05, [flowing-water](flowing-water.md)). The state is
three numbers a place: h, hu and hv. They assume a pressure that is hydrostatic down the vertical, which
holds when the flow runs along a bed of small slope; the information they carry travels at
u ± √(g h), which is the speed a stability limit is set by.

| depth h | 1 cm | 5 cm | 10 cm | 50 cm | 1 m | 3 m | 10 m | 30 m |
|---|---|---|---|---|---|---|---|---|
| √(g h), m/s (*derived*) | 0.31 | 0.70 | 0.99 | 2.21 | 3.13 | 5.42 | 9.90 | 17.2 |

**What they get wrong.** Anything the hydrostatic, depth-averaged layer cannot hold: an overturning
crest, a jet in the air, a plunge pool's three-dimensional roller, spray. In shallow water with no
dispersion every wave steepens until it is a bore (a shock), which is right inside the surf and wrong
offshore, where waves are dispersive; a solver that must carry waves over depth needs a dispersive
extension (Boussinesq-type equations, [§4](#4-breaking-as-something-simulated)). On steep ground the
small-slope assumption is the weak point: the search summaries of Denlinger and O'Connell (2008, a
nonhydrostatic model for steep terrain) and of Maranzoni and Tomirotti (2022, steep-slope shallow-water
equations) say the classical form is derived for slopes under about a tenth and departs from them
substantially past about 20° — **search summaries only, not read**, so neither number is used here.
(2026-12-01, W194: both numbers read as far as an abstract, Costabile and Maranzoni's of 2026, beside
Maranzoni and Tomirotti's of 2022, which gives none; Denlinger and O'Connell still not read. What the
design takes from them is on [water_state](../subsystems/water_state.md#the-mixed-tier-held-to-one-forest-stream-w194).)

**Roll waves.** A uniform flow down a steep bed is itself unstable when the Vedernikov number V passes 1;
V / F = β − 1, β the exponent of the discharge's growth with the area, so in a hydraulically wide
channel **the neutral Froude number is 2 under Chézy friction and 3/2 under Manning's**
([Ponce](https://ponce.sdsu.edu/the_vedernikov_number.html), read). Past it a smooth sheet breaks into
a train of steep surges travelling downstream — a real phenomenon, which the design of steep lined
canals must check for (the page's examples: a channelised river in La Paz at a slope of 0.06, a
photograph in the Swiss Alps); the instability is necessary and not sufficient. A solver that reproduces this on a steep shooting reach is not unstable:
it is right. One that is asked to hold such a reach still is asking the physics for something it does
not do.

### What hydrology uses instead: three cheaper waves

Hydrology drops terms from the momentum equation and keeps the mass equation whole:

- **The local inertial approximation** (Bates, Horritt and Fewtrell 2010, the LISFLOOD-FP scheme) drops
  the advection term and keeps the local acceleration, the pressure gradient, the bed slope and
  friction; flows along x and y are decoupled. Its time step follows the CFL condition and so scales with
  Δx, where the diffusive storage-cell model before it scaled with Δx², which made its stable step **one
  to three orders of magnitude larger** at typical cell sizes and its runs up to **1,120 times faster**
  in their tests; small instabilities and larger depth errors appeared at a Manning's n of 0.01
  ([abstract](https://www.fathom.global/academic-papers/a-simple-inertial-formulation-of-the-shallow-water-equations-for-efficient-two-dimensional-flood-inundation-modelling/)).
  It agrees with the full equations in the lower range of subcritical flow, **Fr under about 0.5**, and
  propagates floods more slowly than they do in unsteady problems (de Almeida and Bates 2013, as a
  search summary of its abstract gives it: **not read**). Cozzolino et al. (2019,
  [abstract](https://arxiv.org/abs/1904.12564v2), read) go further: under the approximation a shock
  always forms at a moving wet/dry front, **a wet bed cannot dry**, some Riemann problems have no
  solution even on a smooth bed, a flood cannot pass a bed drop of the order of its front's height, and
  mechanical energy is not conserved; they call its limits "discouragingly severe" and prefer the full
  equations for most practical uses.
- **The diffusion (diffusive, zero-inertia) wave** drops both acceleration terms: the water surface's
  slope balances friction, so the discharge follows the surface's gradient through Manning's law. It
  carries backwater (a downstream level is felt upstream), so a hollow fills to a level and a pool
  stands. It is HEC-RAS's default two-dimensional set; [what HEC-RAS says of it](#what-hec-ras-solves-in-two-dimensions)
  is below, read at the source, and corrects the first pass's secondary reading, which had it
  recommended for dam-break inundation. An explicit diffusive scheme's stable step falls with Δx²
  (above).
- **The kinematic wave** keeps only the balance of the bed's slope against friction, so the discharge is
  a function of the depth alone (Manning's law, q = h^(5/3) S^(1/2) / n per unit width) and the wave
  travels downstream at dq/dh with no attenuation. With one characteristic, pointing downstream, it
  **has no backwater: it cannot fill a hollow or stand a pool behind a dam** (*derived* from the
  equation's form, the textbook reading; the Ponce pages below say the same of its zero diffusion).

**Where each stops being right** (Ponce, Li and Simons 1978,
[online version](https://ponce.sdsu.edu/applicability_of_kinematic_and_diffusion_models.html), read; and
[Ponce's note on the diffusion wave](https://ponce.sdsu.edu/when_is_the_diffusion_wave_applicable.html), read).
For a disturbance of period T on a bed of slope S₀ under a flow of depth d₀ and speed u₀:

| model | criterion for 95 % accuracy after one period | what it means |
|---|---|---|
| kinematic | T S₀ u₀ / d₀ ≥ **171** (99 %: 873; 90 %: 83) | long slow waves on steep beds |
| diffusion | T S₀ (g / d₀)^½ ≥ **30** (16 for Fr 0.1–0.4, 45 for Fr 0.01–1) | a wider range, with physical attenuation |
| dynamic (full) | below both | short, fast changes: the only one that holds them |

The papers' own examples: overland flow on a slope of 0.01 at 1 ft deep and 4 ft/s is kinematic for
periods past 1.2 h and diffusive past 8.8 min; a river at a slope of 10⁻⁴, 10 ft deep at 3 ft/s, needs 66
days to be kinematic and 1.9 days to be diffusive. **The steeper the bed, the shorter the period each
holds for**: a mountain stream is the kinematic wave's best case and the full equations' worst
(*derived*, below), which is why hydrology routes steep channels kinematically and why a steady
solve on Manning's law (W120's) is already the kinematic answer for constant inflow. Neither cheap wave
holds a step's plunge, a jump or a pool's backwater on a steep stream: those are local and fast.

### What HEC-RAS solves in two dimensions

(W176, 2026-11-25; the U.S. Army Corps of Engineers' Hydrologic Engineering Center's online manuals,
a federal agency's documentation whose footer carries the centre's copyright line; the terms-of-use
page was not read, and only numbers and paraphrase are taken.) Read: the 2D User's Manual's pages
[Shallow Water or Diffusion Wave Equations](https://www.hec.usace.army.mil/confluence/rasdocs/r2dum/latest/running-a-model-with-2d-flow-areas/shallow-water-or-diffusion-wave-equations),
[Selecting an Appropriate Grid Size and Time Step](https://www.hec.usace.army.mil/confluence/rasdocs/r2dum/latest/running-a-model-with-2d-flow-areas/selecting-an-appropriate-grid-size-and-time-step),
[2D Computation Options and Tolerances](https://www.hec.usace.army.mil/confluence/rasdocs/r2dum/latest/running-a-model-with-2d-flow-areas/2d-computation-options-and-tolerances),
[Creating Hydraulic Property Tables](https://www.hec.usace.army.mil/confluence/rasdocs/r2dum/latest/development-of-a-2d-or-combined-1d-2d-model/creating-hydraulic-property-tables-for-2d-flow-areas)
and [Advantages/Capabilities](https://www.hec.usace.army.mil/confluence/rasdocs/r2dum/latest/introduction/hec-ras-2d-modeling-advantages-capabilities);
and the Hydraulic Reference Manual's
[2D Unsteady Flow Hydrodynamics](https://www.hec.usace.army.mil/confluence/rasdocs/ras1dtechref/latest/theoretical-basis-for-one-dimensional-and-two-dimensional-hydrodynamic-calculations/2d-unsteady-flow-hydrodynamics),
whose text was read and **whose equations did not reach the fetch as text**: no equation below is
the manual's own typesetting, and none is pinned from it.

- **The equation sets.** Three: the diffusion wave (the default), and the full shallow-water equations
  in two forms, SWE-ELM (Eulerian–Lagrangian, the original) and SWE-EM (Eulerian, newer, described as
  more conservative of momentum and **explicit**), with optional turbulence (none, a conservative and a
  non-conservative form, longitudinal and transverse mixing coefficients, a Smagorinsky coefficient
  typically 0.05 to 0.2), wind, Coriolis and mud and debris terms. The reference manual's assumptions
  for the full set: incompressible, uniform density, hydrostatic pressure, Reynolds-averaged with an
  eddy viscosity, vertical scales much smaller than horizontal. The diffusion wave drops the unsteady,
  advection and viscous terms where gravity and bed friction dominate, and with the mass equation
  becomes **a single equation in the water surface**. The water surface is the bed plus the depth.
- **What each is for.** The diffusion wave is faster and more stable and serves many floods; the
  manual's own procedure is to build with it, run a second plan with the full equations, and take the
  full equations' answer where the two differ significantly. It names the cases for the full equations:
  highly dynamic floods (**dam breach**, flash floods), abrupt contractions and expansions, very flat
  rivers (under 1 ft a mile, about 0.19 m a km), tidal water, wave propagation and run-up on walls,
  superelevation in tight bends, detailed velocities and levels at structures (which also need very
  small cells and steps), and **mixed regimes, subcritical to supercritical and hydraulic jumps**. (The
  capabilities page says the solver handles mixed flow and jumps without special options; read
  together, the solver runs through them and the diffusion wave does not represent them.) **This
  corrects the first pass**, whose secondary reading listed dam-break inundation among the diffusion
  wave's uses.
- **The solver.** Implicit finite volume (the capabilities page), which is what allows larger steps
  than explicit methods; a time-weighting θ of 1.0 by default (0.5 to 1.0; 1.0 the most stable, about
  0.6 the more accurate and the less stable, the two often alike on river floods); iterated each step
  to a water-surface tolerance of 0.01 ft (3 mm) and a volume tolerance expressed the same way, at most
  20 iterations by default. SWE-EM is the explicit exception.
- **The step.** C = V ΔT / ΔX, with V the flood wave's speed (the celerity) and ΔX the average cell
  size. Targets and maxima: SWE-ELM 1.0 and 3.0; SWE-EM 1.0 and 1.0; diffusion wave 2.0 and 5.0 (the
  page's rearranged form for the diffusion wave, ΔT ≤ 2 ΔX / V, is labelled C = 1.0, which by its own
  definition is C = 2.0: an inconsistency in the page). Cells small where the surface's slope and the
  speed change fast; transitions in cell size gradual; faces aligned with the high ground (levees,
  roads, banks) that holds water back.
- **Sub-grid bathymetry.** Cells need not have flat floors nor faces one height: from the fine terrain
  a preprocessor tabulates **each cell's volume against elevation** and **each face's area, wetted
  perimeter and roughness against elevation**, each face treated as a cross section; the mass equation
  is discretised by finite volumes over those integrals, which is why it pairs with either momentum
  form. The manual's examples: 200 ft and 500 ft cells over a 2 ft terrain, a canal under 100 ft wide
  held in its channel until the stage passes its banks; at least **5 to 7 cells across a channel** where
  in-channel velocities and a varying surface are wanted. A face may take a composite n varying with
  the elevation (n 0.01 to 0.1 being the range the formula was made for; 0.25 to 0.5 suggested for
  buildings).
- **Wetting and drying.** Described as very robust: an area may start dry and take a sudden rush of
  water, and cells may be partly wet (which the sub-grid tables make possible). **No depth threshold
  for a wet cell, nor how a drying cell is handled, is stated in what was read.**

So for this engine: the diffusion wave is a hollow-filler, but by HEC-RAS's own list it is not the
form for an outlet's crest (a mixed regime), a dam's breach, or a pool's level at a structure, which
are the three things [section 8's check](#8-the-check-that-ties-a-simulated-lake-to-the-steady-solve-w176)
holds; and sub-grid tables are how a coarse cell carries a stream narrower than itself, a structure
the design may take for its LOD.

**Manning's law on a steep bed** is itself the weak point: a fixed n is far too smooth for shallow flow
over clasts, which is why [stream-profile](stream-profile.md#sources) took Jarrett's (1984) resistance
n = 0.32 S^0.38 R^−0.16 (R in metres; slopes 0.002 to 0.04 by Jarrett's own report), already read and
pinned there.

### Height-field solvers in graphics

- **Kass and Miller (1990)**: the linearised shallow-water (wave) equation on a height field with the
  speed √(g h) and an implicit integration — named by every later paper below; **not read** (its PDF did
  not parse).
- **The pipe model** (O'Brien and Hodgins 1995; Mei, Decaudin and Hu 2007; Štava et al. 2008). Columns
  of water on a grid exchange water through virtual pipes at their bottoms; a pipe's flux is accelerated
  by the difference of the two columns' surfaces (water plus ground), f ← f·damping + g A Δ(surface)
  Δt / l, the column's depth changes by the net flux over its area, and a column's total outflow is scaled
  by min(1, its water × area / (outflow × Δt)) so that **no column goes negative** — the wet/dry rule
  is that scaling. The fluxes persist from step to step, so the model has inertia, but **no advection
  of momentum**: a fast stream entering a lake does not carry into it but spreads in every direction,
  and two streams side by side flowing opposite ways do not interact if their levels agree; a wave
  forms where water first enters dry ground (the equations and these limits as
  [a WebGPU implementation's write-up](https://lisyarus.github.io/blog/posts/simulating-water-over-terrain.html)
  gives them, secondary; its time steps 0.001 to 0.01 s on cells of about a metre, the step bounded by
  the CFL condition, no timings). Mei et al.'s abstract ([hgpu](https://hgpu.org/?p=2256)) claims
  interactive rates and gives no numbers; their slides
  ([text](https://slidetodoc.com/fast-hydraulic-erosion-simulation-and-visualization-on-gpu/)) give
  512 × 512 grids for the demonstrations and interactive rates up to 1,024 × 1,024 on a GeForce 8800 GTX,
  name "the limitation for the time step" as the fluid solver's weakness, and show no equation.
- **Staggered grids with semi-Lagrangian advection** (Chentanez and Müller 2010; Thürey et al. 2007).
  The full nonlinear equations, depth at cell centres and velocities on faces, momentum advected
  semi-Lagrangian; Chentanez and Müller's abstract (a search summary of the Eurographics page; **the page
  itself refused the fetch and the PDF did not parse**) claims arbitrary terrain slopes, varying depth,
  wet and dry regions, and particles for what the height field cannot hold, in real time on the GPU, with
  no figure. Thürey et al.'s solver as its patent describes it
  ([US 8,204,725](https://patents.google.com/patent/US8204725), read) is the same discretisation,
  inviscid, on the CPU or GPU, with no performance figure.
- **Finite-volume, well-balanced, positivity-preserving schemes** (Audusse et al. 2004's hydrostatic
  reconstruction; Kurganov and Petrova 2007's central-upwind scheme). They conserve mass exactly, keep a
  **lake at rest** exactly at rest over any bed (well-balanced), keep depths non-negative, capture bores
  as shocks with the right jump conditions and allow a discontinuous bed. Brodtkorb, Sætra and Altinakar
  ([abstract](https://hgpu.org/?p=6665), read) ran such a scheme in single precision on a GeForce GTX 480:
  the Malpasset dam break's first 4,000 s on over 480,000 cells of 15 m in 27 s, **530 megacells a
  second** on average, single precision "sufficiently accurate for real-world simulations". Which
  scheme it is the abstract does not say. SERGHEI-SWE (Caviedes-Voullième et al. 2023,
  [GMD 16, 977](https://gmd.copernicus.org/articles/16/977/2023/gmd-16-977-2023.html), read for what is
  taken) is the same family at first order — augmented Roe-type Riemann solvers that keep the balance
  and the depth's positivity over rough topography with wetting and drying, forward Euler, CFL ≤ 0.5,
  double precision — and on the Malpasset case one A100 ran 6.5 times a 48-core CPU node (a V100 3.4,
  an RTX 3070 2.2); it gives no rate in cells a second in its text, and its authors note that a valley
  dry for long periods balances badly across devices. A 2025 study of the same code on A100, H100,
  MI250X and Intel Max devices ([arXiv 2511.01001](https://arxiv.org/html/2511.01001v1), read) puts
  most of its kernels in the **memory-bound** region of the roofline, the flux kernels about 40 % of
  the time: such a solver's cost is the bytes a cell reads and writes a step, which is the number a
  design can budget before it measures.
- **Boussinesq-type solvers** add dispersion for waves that cross depth; Celeris (Tavakkol and Lynett
  2017; [arXiv abstract](https://arxiv.org/abs/1611.05984), read) solves the extended equations by a
  hybrid finite-volume and finite-difference scheme in Direct3D shaders with a moving shoreline, faster
  than real time, validated on breaking and non-breaking benchmarks; a figure of about 50 times real time
  on about 10⁴ points is a GTC poster's as a search summary gives it, **not read**.

### Stability: the step, by the cell and the water

An explicit scheme's step obeys Δt ≤ C Δx / max(|u| + √(g h)); Bollermann, Chen, Kurganov and Noelle
([2014, ar5iv](https://ar5iv.labs.arxiv.org/html/1412.3580), read) run with C = 0.5 by their definition.
At that number (*derived*):

| case | Δx | u, h | Δt ≤ |
|---|---|---|---|
| a stream 5 cm deep at 1 m/s | 0.25 m | 1 m/s, 0.05 m | 0.074 s |
| a still pool 1 m deep | 0.5 m | 0, 1 m | 0.080 s |
| a surf zone 3 m deep at 2 m/s | 0.5 m | 2 m/s, 3 m | 0.034 s |
| the sea 10 m deep | 2 m | 0, 10 m | 0.10 s |
| a 2 m fall's foot (√(2 g h) = 6.3 m/s), 5 cm thick | 0.25 m | 6.3 m/s, 0.05 m | 0.018 s |

So at the world's own rate **one step a 60 Hz frame** (16.7 ms) is inside the limit in every case
above, the fall's foot only just — and a fall is a nappe a height field does not hold anyway
([waterfalls](waterfalls.md)); a world clock run faster than real time multiplies the steps by its rate,
and a finer cell divides the step in proportion. A diffusive explicit scheme has no such bound by speed
but one by Δx² over the diffusivity, which grows without bound on a flat water surface — the reason the
storage-cell model's steps were so small (Bates et al., above).

## 2. A source that fills downhill, a dam that fills and overflows

**What each family does at a wet/dry front.**

- **Pipe model**: the outflow scaling keeps every column non-negative, so a front advances cell by cell
  as water arrives and a hollow fills to its spill and spills; with no momentum advection the front is
  pushed by the surface's slope alone, so a sheet running down a steep slope reaches the bottom and
  spreads, and its run-out is not carried (read, secondary, above).
- **Finite-volume shallow water**: positivity is not free. Bollermann et al. (read) show that Kurganov
  and Petrova's correction for a negative reconstructed depth breaks the scheme's balance, and that with
  forward Euler a step small enough to guarantee positivity at a partly wet cell can be arbitrarily
  small; their remedy keeps the free surface level across a partly flooded cell (well-balanced at the
  front) and cuts only the outgoing fluxes of a cell that would run empty within the step (a local
  "draining time"), so the global step stays the CFL step, with velocity taken as zero where a cell's
  depth is under 10⁻⁹. Their tests are gentle slopes only (about 0.05 and ±3°), so **how such a front
  behaves on a mountain stream's slope is not in what was read**.
- **Local inertial**: cannot dry a wet bed and stands a shock at every moving front (Cozzolino et al.,
  above): a pool cannot drain away through it and a source's front is a step.
- **Diffusion wave**: fills hollows and stands pools (backwater), the way flood-inundation tools fill a
  floodplain; its explicit step collapses where the surface is flat.
- **Kinematic wave**: fills nothing; the steady channel solve's lakes are found by another algorithm.

**Pooling and spilling.** Two published ways: a dynamic solver that is well-balanced (a lake at rest
stays exactly at rest, so a full hollow neither leaks nor sloshes numerically), with the outflow over the
lip found by the equations themselves (over a broad crest the flow passes critical depth, the textbook
reading; the weir law Q = C L H^(3/2) is the steady consequence. Its much-quoted C of 3.33 is Francis's
for a thin plate, in feet and seconds, 1.84 m^½/s (*derived*): USBR, *Water Measurement Manual*, chapter 7,
§§9 and 10, and table A7-3, read, and not an average over weirs, as this page had it;
an ideal broad crest, critical at its end and losing nothing, gives C = (2/3)^(3/2) √g = 1.705 m^½/s,
which is 3.09 ft^½/s, so the thin plate's 3.33 is some 8 % over the ideal crest's, *derived*,
[§8](#8-the-check-that-ties-a-simulated-lake-to-the-steady-solve-w176)); and a static one that the channels
capability already uses for the year's mean — Barnes et al.'s Fill-Spill-Merge, each hollow's balance of
inflow against evaporation and seepage deciding its level ([channels](../subsystems/channels.md#hollows)).
The second is the steady state the first reaches under constant inflow, which makes it the first's
initial condition and its check.

**How long filling takes** (*derived*, a hollow of vertical sides: volume over inflow): the plan's
smallest basin, 200 m² filled a metre, at 10 l/s is **5.6 hours** and at link 17's 0.29 m³/s 11 minutes;
a 40 m pond with a metre of mean depth (1,257 m³) at the 44 l/s of the stretch near mark 482 is **7.9
hours**. At the world's own rate a dam an author builds across a forest stream fills over a working
day; that is the physics, and it is a design question (section 7), not a solver's.

## 3. The ground takes water until it is saturated

**The laws** (Ravi and Williams 1998, EPA/600/R-97/128a, §§3 to 5, read for the forms below, in this
page's symbols; Green and Ampt's own paper of 1911, §11, read, integrates the same sharp front):

- **Green and Ampt (1911)**: a sharp wetting front moving down into soil of uniform initial moisture;
  the rate f = K (1 + ψ Δθ / F) and the cumulative depth F = K t + ψ Δθ ln(1 + F / (ψ Δθ)), with K an
  **effective** conductivity, about half the saturated one (the report's §4.3; W415, below the table; the
  encyclopaedia's infiltration article has the saturated one here), ψ the suction at the front, Δθ the
  moisture deficit (saturated less initial) and the ponded depth taken as negligible. The rate starts
  high (capillarity dominates while F is small) and **falls towards K, not to zero**: over a deep unsaturated soil the front keeps moving down
  under gravity at K forever. The cumulative form is implicit and is solved numerically.
- **Horton**: empirical, f = f_c + (f₀ − f_c) e^(−k t), cumulative f_c t + (f₀ − f_c)(1 − e^(−k t)) / k;
  f_c the rate after saturation, which the SWMM guidance sets to the saturated conductivity.
- **Philip (1957)**: the series solution's first two terms, cumulative I = S t^½ + A₁ t and rate
  i = ½ S t^(−½) + A₁, with S the sorptivity (m s^(−½), the capacity to take water by capillarity);
  that it is valid for short times only is the encyclopaedia's statement, not in the report's part read
  (how short is itself disputed, as a search summary of Vrugt and Hopmans says: not read).
- **Kostiakov**: f = a k t^(a−1), which goes to zero; a second form (Mezencev's in the report,
  Kostiakov–Lewis elsewhere) adds a final rate.
- **Richards' equation**: the general unsaturated-flow equation these approximate; nonlinear and costly
  to solve (that a solver may fail to settle on an answer is the encyclopaedia's only, and pins nothing).

**Constants by soil** (Rawls, Brakensiek and Miller 1983 and Rawls et al. 1993 as two manuals tabulate
them, both read whole for the table, neither stating a licence; the source itself **not read**, W176
below; SI by *derived* conversion, 1 in = 25.4 mm). The table as the two manuals print it, in inches
and inches an hour, converted:

| texture | θ_s (range) | θ_e (range), TxDOT's "initial" | ψ, TxDOT / SWMM (mm) | K_s, saturated: TxDOT (mm/h) | K, effective by the reading below: SWMM (mm/h) | ratio |
|---|---|---|---|---|---|---|
| sand | 0.437 (0.374–0.500) | 0.417 (0.354–0.480) | 49.5 / 49.0 | 236 | 120 | 2.0 |
| loamy sand | 0.437 (0.363–0.506) | 0.401 (0.329–0.473) | 61.2 / 61.0 | 59.7 | 30.0 | 2.0 |
| sandy loam | 0.453 (0.351–0.555) | 0.412 (0.283–0.541) | 110 / 110 | 21.8 | 10.9 | 2.0 |
| loam | 0.463 (0.375–0.551) | 0.434 (0.334–0.534) | 88.9 / 88.9 | 13.2 | 3.3 | 4.0 |
| silt loam | 0.501 (0.420–0.582) | 0.486 (0.394–0.578) | 167 / 170 | 6.9 | 6.6 | 1.0 |
| sandy clay loam | 0.398 (0.332–0.464) | 0.330 (0.235–0.425) | 218 / 220 | 3.0 | 1.5 | 2.0 |
| clay loam | 0.464 (0.409–0.519) | 0.309 (0.279–0.501) | 209 / 210 | 2.0 | 1.0 | 2.0 |
| silty clay loam | 0.471 (0.418–0.524) | 0.432 (0.347–0.517) | 273 / 270 | 2.0 | 1.0 | 2.0 |
| sandy clay | 0.430 (0.370–0.490) | 0.321 (0.207–0.435) | 239 / 240 | 1.3 | 0.5 | 2.5 |
| silty clay | 0.479 (0.425–0.533) | 0.423 (0.334–0.512) | 292 / 290 | 1.0 | 0.5 | 2.0 |
| clay | 0.475 (0.427–0.523) | 0.385 (0.269–0.501) | 316 / 320 | 0.5 | 0.25 | 2.0 |

[TxDOT's hydraulic design manual](https://www.txdot.gov/manuals/des/hyd/chapter-4--hydrology/section-13--hydrograph-method/green-and-ampt-loss-model.html)
(Table 4-27) cites "Rawls et al. (1993)" with no title (probably the Handbook of Hydrology's
infiltration chapter; not reached); [a SWMM help page](https://tbn2net.com/help/SOLIDOSen/SwmmInfiltration.html)
cites "Rawls et al. (1983), J. Hyd. Engr., 109:1316", where the paper is Rawls, Brakensiek and Miller,
*J. Hydraulic Engineering* 109(1), 62–70, and page 1316 is the first page of Rawls, Brakensiek and
Saxton (1982), *Trans. ASAE* 25(5), so the help page's citation joins the two (the two papers'
citations as a search gives them: **search, not read**).

**What the second pass corrects** (W176, 2026-11-25). The first pass called the K columns "1993" and
"1983" and their difference "the spread between the two publications". **They are most likely two
different quantities, not a spread** — and that rests on their ratio, not on their labels: **both
manuals label their column the saturated hydraulic conductivity** (TxDOT's outright; SWMM's table sits
under its Horton minimum rate, "equivalent to" the saturated conductivity, and its Green–Ampt section
names the parameter the soil's saturated conductivity). TxDOT's is twice SWMM's in nine classes of
eleven to the tables' rounding (*derived*, the ratio column), four times on loam and once on silt
loam; and **the two exceptions disappear if SWMM's loam (0.13 in/h) and silt loam (0.26 in/h) are
swapped**, all eleven classes then sitting at 2 (0.52 / 0.26 and 0.27 / 0.13; *derived*), which points
to a transposition in that table. **A constant factor of two is what the law's own conductivity gives**
(W415, 2026-12-25; until then this page had it as a reading). An EPA report on infiltration models (Ravi
and Williams 1998, EPA/600/R-97/128a, §4.3, after Bouwer 1966, whose paper was not opened) has the K of
Green and Ampt's law an **effective** conductivity, about half the saturated one, because air stays in
the wetted soil. By that rule TxDOT's column is the saturated K_s and
SWMM's the effective K, whatever the second manual calls it. What was noted of the report is the rule
and nothing of these two tables, so that SWMM's column was made by it still rests on the ratio; and the
rule fits loam (four times apart) and silt loam (once) only with those two rows swapped. The
porosity, its range and the suction are the same table in both (ψ to the tables' rounding), so the
moisture and the suction are one set of 1983 numbers. TxDOT's second moisture column, which the first
pass set aside as "initial content", **reads as the effective porosity** θ_e, the porosity less the
residual water: from read numbers, the saturated content less that column is small and positive in
every class (sand 0.020, loamy sand 0.036, sandy loam 0.041, loam 0.029, silt loam 0.015, sandy clay
loam 0.068, clay loam 0.155, silty clay loam 0.039, sandy clay 0.109, silty clay 0.056, clay 0.090;
*derived*), which is what a residual water content looks like and not an initial one; and a search
summary of a course's copy of the same table names the column effective porosity with sand at 0.417
and loam at 0.434 (search summary, **not read**; it identifies the column and gives no number used).
**If that reading holds**, a Green–Ampt deficit Δθ for a dry soil is up to θ_e, not θ_s; until the
1983 table is read, a design takes Δθ ≤ θ_e as the conservative bound.

**The K a step is given is the effective one** (W415). A saturated figure, from a soil table or a
measurement, is halved by whoever hands it over: half of TxDOT's column, which on loam is 6.6 mm/h and
not the 3.3 SWMM's table prints there. The engine's step halves nothing, since it cannot tell which
figure it was given; its input is named for what it takes
(`Inputs::ground_effective_conductivity_m_per_s`, [water_state](../subsystems/water_state.md)). A
saturated figure handed over whole takes water too fast: by √2 while capillarity rules, where F is about
√(2 K ψ Δθ t), and by 2 once the rate has settled to K (*derived*). The half is an "about", and what the
1983 paper says of its own K is still not read, so **K stays a scene number**, with the saturated column
as its upper bound.

**Rawls, Brakensiek and Miller (1983) at the source.** Its only copy found as a file is a scan on a
state agency's server; the fetch returned compressed image streams and no text, so the paper is
**not read**, its tables included, and nothing is taken from it directly. What a search summary of its
abstract gives (**not read**): about 5,000 soil horizons, Green–Ampt parameters (effective porosity,
wetting-front capillary pressure, conductivity) that could not be assigned by soil order or suborder,
and a procedure to estimate them from soil-survey properties. Its text stands under the society's
copyright (ASCE, the journal's publisher); a number is taken from it only as a fact with its citation,
and none is taken here. **The ranges of ψ and of K within a class** appear in neither manual and were
**not read**; the 1982 paper's saturated conductivities were not reached either. A second-hand table of another data set (Clapp and Hornberger's 1,845 soils,
through Dingman, on [CSDMS's TopoFlow page](https://csdms.colorado.edu/wiki/Model_help:TopoFlow-Soil_Properties_Page),
read, no licence stated) gives standard deviations of a Brooks–Corey air-entry head as large as its
mean in every class: that is the spread within a texture to expect, and it is a different model's.

The SWMM page's Horton guidance stands as read: **f₀ for dry soils with little vegetation 127 mm/h on
sand, 76 on loam, 25 on clay, twice that under dense vegetation; divided by 3 at field capacity and by
1.5 to 2.5 when partly dry; the decay k 2 to 7 per hour; a saturated soil drying completely in 2 to 14
days**. Field conductivities spread over decades from gravel to clay (the table above spans a factor of
some 470 from sand to clay alone, *derived*); Bear's (1972) table of them was **not opened**.

**What a stream loses** (*derived*; at TxDOT's saturated K, the upper of the two columns, and at
SWMM's where named). A bed losing at K a square metre (Green and Ampt's late rate, the
unit-gradient limit) takes from a stream 1 m wide, per metre of channel: on the 1993 sand 65 ml/s, on loam
3.7 ml/s, on clay 0.14 ml/s. A 10 l/s stream would be gone in about **150 m of sand, 2.7 km of loam (10.9
km at the 1983 value), 70 km of clay**. **At the effective K, half of TxDOT's, each loss halves and each
reach doubles**: about 300 m of sand, 5.5 km of loam, 140 km of clay (W415, *derived*), and those are the
law's own settled figures. While the bed is still taking water by capillarity the rate is
higher: with loam's ψ of 89 mm and a deficit of 0.3 (a choice for the example), f is 3.7 K at F = 10 mm
and nears K once F passes ψ Δθ ≈ 27 mm, an hour or two of loam's K. So a stream released onto dry ground
advances slowly over a bed that drinks hard, and once the bed is wet its loss settles to K; **it stops
losing only where the ground below has no more room** — a finite soil store full, or a water table at the
surface. A metre of loam with a deficit of 0.3 holds 300 mm, taken at a steady K in about 23 hours at
loam's saturated K and 45 at the effective one (*derived*).

**Losing and gaining reaches** ([USBR, Yuma](https://www.usbr.gov/lc/yuma/programs/YAWMS/GROUNDWATER_river.html),
read, after a USGS study). A stream gains where the water table beside it stands above its surface and
loses where it stands below; a **connected** losing reach touches the saturated zone and loses by the
difference between its stage and the water table, a **disconnected** one has an unsaturated zone under it
and loses at a rate independent of that difference, and if its seepage outpaces what the saturated zone
carries away a groundwater mound grows under it. A river can turn from gaining to losing during a high
flow until its stage recedes (the Colorado near Yuma after the 1983 flood). The USGS's own circular on
the subject refused the fetch; bank storage and the hyporheic exchange are therefore **not read**. Losses
along ephemeral channels are standardised per kilometre of reach in the transmission-loss literature
(Lane 1983 and the Walnut Gulch studies), as search summaries say: **not read**, no figure used.

**What a cell needs** (from the laws' forms): Green and Ampt needs, per place, the depth already taken
F (or the front's depth) against static K, ψ and Δθ; Horton the time since the soil was dry, or its
current capacity, against f₀, f_c and k with a recovery rate between wettings (SWMM's drying time); a
store that ends the loss needs its capacity (the soil's depth times its deficit) and what it holds; a
connected reach needs a water table's height. The smallest that gives "absorbs until saturated" is
**one number a cell, the water the ground there holds, against a capacity and a K that are static** —
section 7 weighs it.

## 4. Breaking as something simulated

### At a shore

**The criteria** are on [shore-mechanics](shore-mechanics.md#breaking) and stand: depth-limited breaking
at H = 0.78 d (McCowan), the steepness limit H/L = 0.142 tanh(k d) (Miche), the breaker's type by the
surf similarity number (Battjes 1974), a random sea's dissipation as a bore's times the fraction broken
(Battjes and Janssen 1978). Offshore, the probability that a dominant wave breaks is near zero below a
threshold of the significant steepness and grows near-quadratically past it, correlated at 0.78 over Lake
Washington, the Black Sea and the Southern Ocean for wavelengths of 3 to 300 m and winds of 5 to 20 m/s
(Banner, Babanin and Young 2000, [abstract](https://researchportalplus.anu.edu.au/en/publications/breaking-probability-for-dominant-waves-on-the-sea-surface/),
read; the threshold's value, 0.055 in a later paper's quotation, is a search summary's: **not read**).

**How a phase-resolving solver breaks a wave** ([FUNWAVE-TVD's documentation](https://fengyanshi.github.io/build/html/wavebreaking.html),
read):

- **By the shock itself** (Tonelli and Petti 2009): where the wave height over the total depth passes
  **0.8**, the Boussinesq equations are switched to the nonlinear shallow-water equations in those cells,
  and the shock-capturing scheme treats the broken front as a bore; the bore's jump conditions dissipate
  the energy a broken wave loses, with no breaking parameter beyond the switch.
- **By an eddy viscosity** (Kennedy et al. 2000): a viscosity ν = B δ_b² (h + η) η_t is added where the
  surface rises fast, δ_b = 1.2, B = 1 while breaking; breaking starts where η_t passes
  **C₁ √(g h)** and stops where it falls under **C₂ √(g h)**, Kennedy's C₁ = 0.65 and C₂ = 0.15 (0.45 and
  0.35 for the Vincent and Briggs benchmark; Choi et al. 2018 found C₁ should be smaller and C₂ larger to
  match laboratory data). FUNWAVE-TVD starts the viscosity at once, without Kennedy's ramp, having met no
  instability.
- **The roller** (Schäffer, Madsen and Deigaard 1993): a volume of water carried on the front face at
  the wave's speed, whose thickness comes from the face's geometry, with a 20° greatest breaking angle that
  caps the roller's thickness ratio at 0.1638 in FUNWAVE's form, and a roller speed of 1.3 √(g h) in the
  original, √(g d) in FUNWAVE's (read on the same page); the roller's excess momentum drives the undertow.
  The original's terminal angle and its decay time are **not read**.

**Graphics' height-field breaking** (Thürey et al. 2007 via [the patent](https://patents.google.com/patent/US8204725),
read): after each shallow-water step, grid points whose surface gradient exceeds t_H = ¼ g Δt / Δx and
whose velocity opposes the gradient (∇H · **u** < 0, the front of a wave and not its back) are
candidates; regions two cells round them are grouped, a wave line is traced along each crest a cell apart
and advected, and an overturning sheet of particles is launched from it at the line's speed raised by the
crest's height; where the sheet falls back it adds height to the grid and spawns spray and foam
particles. No lifetime or count is given. Chentanez and Müller (2010) turn what the height field cannot
hold into spray, splash and foam particles exchanging mass and momentum with the grid (abstract, as a
search summary gives it).

**Where the energy goes.** In a shock-capturing solver the loss is the bore's: per unit width, ρ g q times
the jump's head loss (h₂ − h₁)³ / (4 h₁ h₂) ([below](#in-a-stream)). **q is the discharge through the front
in the front's own frame**, √(g h₁ h₂ (h₁ + h₂) / 2): the stream's own for a jump that stands, h₁ |u₁ − c| for
a bore running at c, and never h₁ u₁, which is zero in still water. A share of it goes
into entraining air against buoyancy — 30 to 50 % in Melville, Loewen and Lamarre's 1992 review, as a
search summary gives it: **not read** (tried again on 2026-12-22 for W193: the review is closed, and
Lamarre and Melville's 1994 paper is a scan whose text did not come out and whose abstract does not
state the share), and mostly less in later work ([the foam's numbers](#the-foams-numbers)). The whitecap's
foam cover is proportional to the dissipation ([§5](#5-foam-as-a-consequence)).

### In a stream

**Hydraulic jumps against the Froude number** (Bradley and Peterka 1955, USBR report Hyd-399, section 1,
read, for the classes and the depth ratio, its fig. 5): Bélanger's sequent depth
h₂/h₁ = ½(√(1 + 8 Fr₁²) − 1) and the head loss (h₂ − h₁)³ / (4 h₁ h₂), in metres, which is the energy
before the jump less the energy after it (*derived*; Ponce's pages, read 2026-12-22, print the same), Fr₁
and the loss's q (§4 above) in the frame the jump stands in:

| jump | from Fr₁ | h₂/h₁ there (from the relation) | energy lost there (from the relations) |
|---|---|---|---|
| undular | 1 | 1 | 0 |
| weak | 1.7 | 2 (1.96) | 5 % (4.6 %) |
| oscillating | 2.5 | 3.1 (3.07) | 15 % (17.5 %) |
| steady | 4.5 | 5.9 (5.88) | 45 % (44 %) |
| strong | 9 | 12 (12.2) | 70 % (70 %) |

The first figure of each pair is this page's since 2026-11-24, a rounding first read in an encyclopaedia;
the one in brackets is the relation at the class's lower bound (*derived*). They differ in earnest only in
the loss at 2.5. **The 2 at Fr₁ 1.7 carries a constant**, the water state's least rise of a front
([water_state](../subsystems/water_state.md), `k_front_rise`, 2^¼ − 1 = 0.19; 1.96 would give 0.18). The
bounds are the report's, which says they overlap; the losses it measured are about 7 % at Fr₁ 2, 45 to
70 % from 4.5 to 9 and up to 85 % above, and the names are not all its own. A jump is about 4 (weak) to
6.2 (steady and strong) downstream depths long: the report measured the length (its fig. 7, a curve that
did not read; an example has 6.1 at Fr₁ 6.3), so the range is still the encyclopaedia's and pins nothing.
The engine's solve already places jumps and Smetana's roller length
([stream-profile](stream-profile.md#sources)), and natural jumps in a step-pool bed are submerged and
aerated unevenly ([white-water](white-water.md#what-white-water-is)). An undular jump (Fr₁ under 1.7) is
standing waves with no white: that is where the engine's standing-wave band already sits.

**Steps and plunges** are falls ([waterfalls](waterfalls.md)): a nappe's break-up length and its foot's
plunge are there, and a height field holds neither the nappe nor the pool's roller; a state on a grid can
take the foot as a source of momentum and air at the foot's cell.

**Self-aeration on a steep chute** ([Chanson's page](https://staff.civil.uq.edu.au/h.chanson/self_aer.html),
read): free-surface aeration starts at the **inception point, where the turbulent boundary layer growing
from the bed reaches the surface** (widely accepted for steep chutes, not on flat waterways); downstream
the mean air concentration tends, on a very long chute, to an equilibrium **C_e = 0.9 sin θ** of the slope
θ (the page's footnote); the entrained air lowers the friction (the drag reduction: a friction ratio of 0.92 at
a mean air content of 0.2, 0.52 at 0.5, 0.25 at 0.7). The speed a surface needs to entrain air, about a
metre a second, is [white-water's](white-water.md#what-white-water-is).

## 5. Foam as a consequence

**Whitecap cover against wind** stays as [white-water](white-water.md#what-white-water-is) read it:
Monahan and O'Muircheartaigh's W = 3.84 × 10⁻⁶ U₁₀^3.41, the sum of the active crests (stage A) and the
decaying patches (stage B). **Against dissipation** (Callaghan 2018, *J. Phys. Oceanogr.* 48,
[abstract](https://spiral.imperial.ac.uk/handle/10044/1/63522), read): from an energy balance, the whole
cover and the cover of the growing phase are each **linearly proportional to the breaking dissipation
rate** and **inversely proportional to the depth the bubble plume reaches** during active breaking; the
depth varies with the wave's scale and slope, so no single relation of dissipation to cover holds
everywhere; above about 12 m/s the dissipation is largely balanced by the wind's input, below it the ratio
falls quickly under one. Callaghan, Deane and Stokes (2024, read as text on 2026-12-24)
found laboratory and ocean whitecaps' scaled foam areas evolving alike, with similar growth and
decay times.

**How long foam and a plume last.** A whitecap's foam decays with e-folding times of 0.2 to 10.4 s an event,
longer for larger patches (Callaghan et al. 2012, [white-water](white-water.md#what-white-water-is)'s
reading). The plume under it loses most of its air within the first wave period (Lamarre 1993's thesis, 95
% of the entrained volume as a search summary gives it: **not read**). Fresh water's bubbles merge and
burst within about a second (recalled) and a stream's white clears over V d / u_r, a plume's depth d
carried at the speed V while its bubbles rise at u_r ≈ 0.25 m/s (white-water's reading, recalled there).
**Measured, fresh water's foam lasts longer than that second**: laboratory whitecaps faded by e in 2.54 s
in fresh water and 3.85 s in salt (Monahan and Zietlow 1969, a secondary reading).

**How foam is carried.** A surface concentration φ (the share of the surface white, or foam's area density)
riding the surface's velocity **u**_s obeys ∂φ/∂t + ∇·(φ **u**_s) = S − φ / τ (*derived*: conservation
of a surface tracer with a source and an exponential decay, not a law read from a source): where the
surface diverges (behind a bore, where a jet surfaces, a boil) foam spreads and thins; where it converges
(eddy lines, the edge of a backwater, a pool's slack side) it gathers into lines and rafts, which is what
the engine's lace already draws as lines
([water](../subsystems/water.md#the-foams-pattern)). The sea shows the same at a larger scale: where
Langmuir circulation's surface flow converges, foam and flotsam gather within 15 to 20 minutes into
windrows along the wind, in most cases once it passes 3 to 5 m/s (van Sebille et al. 2020, §4.7,
read; NOAA's 2016 aid for oil observers, read, has them start at about 6 knots, 3 m/s, their spacing
mostly under 100 m, down to a few metres, and sometimes more). A spacing of 1 to 300 m and the windrows' breaking up in strong winds are
the encyclopaedia's only (Leibovich's review of 1983, their likely source, refused the fetch) and pin
nothing. S is the breaking's: proportional to the dissipation (Callaghan) and
gated by the speed that entrains air (Chanson); τ is fresh water's second or the sea's seconds. The same equation serves a stream's white downstream of a step and a beach's foam behind a bore.

### The foam's numbers

(W193, 2026-12-22.) What `water_state::foam_config` holds, and how far each number's source was read.
The carried amount is **a volume of air an area of water (m)**, so its concentration is metres of air a
metre of water; how much white that is belongs to the drawing.

| number | value | from | how firm |
|---|---|---|---|
| air a joule holds | 0.2 / (ρ g d) m³/J, d the plume's depth | *derived*: keeping a volume V of air at a depth d takes ρ g V d; the form is Callaghan's (2018, abstract read, above), cover proportional to the dissipation and inverse in the plume's depth | the form firm |
| the share | 0.2 (2026-12-23; first written 0.4) | **the engine's own**: the middle of 0.17 to 0.22, what the surf zone's studies give (Hoque 2002, below), a secondary reading. The one study read since (Hossain 2024, below) has 0.13 to 0.18, so 0.2 stands a little over it. The 0.4 was recalled, the middle of the 30 to 50 % a search summary gives for breaking waves (§4) and near the top of the published 0.04 to 0.5 | one source read, under it; still over what a jump's air gives (below) |
| the speed that takes air in | 1.0 m/s | **the engine's own**, inside what was read on 2026-12-24: Chanson (1995, gas transfer at hydraulic jumps), about 0.8 to 1 m/s for jumps and vertical plunging jets in turbulent flow; Chanson, Aoki and Hoque (2004), 0.73 to 1.58 m/s for round jets; Falvey and Ervine (1988), 1 m/s for an impinging jet and, in general, about 0.25 m/s over the turbulence intensity. A search summary of one of 2009 gives 0.5 to 2 m/s | the range read, the value the engine's |
| fresh water's decay | d / 0.25 m/s | the rise of 0.25 m/s is **the engine's own**, inside the 0.2 to 0.3 m/s read ([white-water](white-water.md#what-was-read-and-how-far)'s table); a plume clears as its bubbles rise (white-water's u_r; "within about a second" above): one second for d = 0.25 m | the engine's form; short against the 2.54 s of fresh foam (below) |
| salt water's decay | 2.6 s | Callaghan et al. (2012), "Observed variation in the decay time of oceanic whitecap foam", abstract read as OpenAlex's record gives it: 552 breakers, 0.2 to 10.4 s an event, the area-weighted mean of four periods 1.4 to 4.8 s; 2.6 is those two's geometric mean (*derived*) | the range read, the choice the engine's |
| the plume's depth d | the caller's; a live domain's default 0.25 m | none: a stream's and a small bore's depth, the engine's | a guess, stated |
| the rise that marks breaking | 0.65 √(g h) | Kennedy's onset, ADR-0080's gate, as FUNWAVE-TVD's documentation gives it (§4) | read there; the paper itself not |

**What the literature gives for them** (a second search, 2026-12-22). Every row is a **secondary
reading**: *extract*, a figure the search returned from the paper's indexed text or abstract, the page
round it not seen; *through*, another text reports it; the few marked *read* were read as text on
2026-12-24. The other papers' own pages refused the fetch or came as undecoded PDFs. Citations are in
[the list](#the-sources-and-how-far-each-was-read).

| number | range | conditions | source | secondary reading |
|---|---|---|---|---|
| share, breakers | 0.30–0.50 | laboratory, deep water, void-fraction probes | Lamarre 1993; Melville et al. 1992 | extract |
| | 0.17–0.22 | **surf-zone waves** in a channel, by a bubble model; spilling 0.18–0.22, plunging 0.17–0.19 | Hoque 2002 | extract |
| | 0.04–0.09, or 0.065–0.14 with the splash | laboratory, optical probes; each called a minimum | Blenkinsopp 2007; Blenkinsopp and Chaplin 2007 | extract; through Rojas and Loewen 2010 |
| | 0.10–0.35 | plunging, simulated in two dimensions | Iafrati 2011 | through later papers' summaries |
| | at most 0.16–0.18 plunging, 0.13–0.16 spilling | irregular breakers, by three bubble models; said there to agree with Hoque and Aoki 2005 | Hossain 2024 | read |
| share, a jump | 0.05–0.07; 0.07–0.14 by a larger flux | *derived* below: no source states one | Rajaratnam 1967; Chanson's group (a flux of 0.30, Fr₁ 5.1–10, seen once and not found again) | through a publisher's topic page; extract |
| inception | 0.66–1.41 m/s | hydraulic jump, channel 0.3 m wide | Chanson 1993 | through the same topic page; and in Chanson 1995's table 1, read, where the channel seems 0.25 m wide (a scan, its columns uncertain) |
| | 1–2 m/s | hydraulic jump, turbulent inflow | Chanson, report CH57/05 | extract |
| | 0.73, 1.03, 1.58; 0.9–1.1; about 0.8 to 3.5 m/s | plunging jets: round, 6.8, 12.5 and 25 mm; plane; plane, from rough to very smooth | Chanson, Aoki, Hoque 2004; Bertola et al. 2018; Cummings and Chanson 1999 | read; extract; read |
| rise | 0.22 m/s | bubbles over 1 mm | Maxworthy et al. 1996 | through Dev et al. 2024, itself read |
| | 0.30, 0.24, 0.26 m/s at 2, 5, 10 mm | *derived* from Comolet's formula (1979), still water; turbulence slows it, by how much not found | Chanson | extract; Chanson, Aoki and Hoque 2004, read, credit him with 0.25–0.3 for 0.5–5 mm |
| fresh foam's decay | **2.54 s**, salt 3.85 s beside it | laboratory whitecaps, water dropped into a tank | Monahan and Zietlow 1969 | through Wu 2000, an extract |
| | the plume's own clearing, about one to one | clean sea water in a laboratory; surfactants outlast it | Callaghan et al. 2017 | extract |

*The share.* The breakers' figures differ tenfold at their ends and nothing found settles them; Hoque's
is the one for a surf zone, which a bore on this grid stands for. **For a jump** what is measured is the
air drawn in over the water's discharge, β = 0.018 (Fr₁ − 1)^1.245 in an open rectangular channel, Fr₁
2.4 to 8.7 (Rajaratnam; the exponent garbled in the page, to be confirmed in print). Holding a flux β q
at a mean depth d takes ρ g β q d and the jump loses ρ g q ΔE, so the share is β d / ΔE (*derived*):
0.05 to 0.07 over that whole range with d = h₂ / 2, which is assumed, and twice that at d = h₂. So the
literature bears out the form, air in proportion to the loss, and not the number: for the reference's
standing jump (a Froude number of 3.2) 0.2 would give, were its whole loss fed, 0.27 m³ of air a cubic
metre of water against the correlation's 0.047 (fits for closed conduits, Wisner 1965 and Kalinske and
Robertson 1943 through the same page, come to 0.041 and 0.019 there). **The readings suggest 0.2 for a sea's breaker and a surf
bore and 0.1 for a stream's jump**. The constant is the first; a jump's own share is owed, with the
drawing and once ADR-0091 is accepted (roadmap W193, T391). One thing pulls the other
way: what is seen is the air present and not the flux, and over that jump's roller, 3.6 m long, 0.2 holds
a mean air content of about 0.1 and 0.1 about 0.05 (*derived*), where natural jumps have about 0.25
([white-water](white-water.md#what-was-read-and-how-far): Pasternack's project pages; the paper's abstract has no mean). A white
that looks too thin at a lower share wants a longer life or the drawing's scale, not the share.

*The inception speed* of 1.0 is inside the range measured on jumps. It decides only where the shallow
side is under 0.10 m deep: past that a front's w ≥ √(g h_a) is over 1 m/s already. No figure for a
sea's breaker was found.

*The decays.* d / u_r is the plume's clearing (stirred evenly and leaving at its top, the air held falls
as exp(−t u_r / d), *derived*), which clean water's foam follows by Callaghan et al. (2017). At the default
d it is 1 s, so **a stream's white may clear too soon against the 2.54 s measured on fresh foam**; d =
0.64 m would give 2.5 s, but d divides the air made as well. Salt's 2.6 s is inside the field's 1.4 to
4.8 s, under the laboratory's 3.85 s. No decay measured in a stream was found.

## 6. What interactive graphics has shipped or published

Few of the published real-time methods give a cost with a grid, a step and a time; the table says what
each gives and how it was read.

| method | what it simulates | stated cost | read |
|---|---|---|---|
| Kass and Miller 1990 | linearised height field, implicit | — | not read |
| Mei, Decaudin, Hu 2007; Štava et al. 2008 (pipe model) | water and erosion on a terrain height field, GPU | 512² in demonstrations, interactive to 1,024², GeForce 8800 GTX; no times | abstract, slides' text |
| Planet Coaster 2 | wave pools and shore waves by the hydrostatic pipe model on 1 m cells, CPU SIMD eight cells at once, waves made by removing and adding water; ripples and flow round guests by a 2-D shallow-water solver (semi-Lagrangian, Crank–Nicolson, preconditioned conjugate gradient) on the GPU with a foam layer carried by the flow | no times; stability needed "trial and error" at up to five times real time | [Game Developer deep dive](https://www.gamedeveloper.com/programming/deep-dive-crafting-detailed-and-dynamic-water-in-planet-coaster-2), read |
| Timberborn | the pipe model, by a third party's account | — | not read (the developers' article was not found) |
| Yuksel, House, Keyser 2007, wave particles | surface waves as particles splatted to a warped height field; reflections off boundaries; no significant global flow | 1,681 boats and 295,856 faces at 4.8 fps, GeForce 7900 GTX, the rigid bodies the bottleneck | [project page](http://www.cemyuksel.com/research/waveparticles/), read |
| Thürey et al. 2007 | breaking fronts detected in a shallow-water grid, overturning sheets of particles | none | patent, read |
| Yu, Neyret, Bruneton, Holzschuch 2009 | a river's steady flow from its boundaries, detail advected in screen space | — | search summary only |
| Chentanez and Müller 2010 | full shallow water on terrain with wet/dry, particles for spray, splash, foam; small waves carried by the flow | "real time" on the GPU, no figure | search summary of the abstract |
| Brodtkorb, Sætra, Altinakar 2011 | well-balanced finite volume with dry states, single precision | 530 Mcells/s, GTX 480 | abstract |
| Tavakkol and Lynett 2017, Celeris | extended Boussinesq with moving shoreline, breaking, Direct3D | faster than real time | abstract |
| Jeschke et al. 2018, water surface wavelets | amplitudes over space, frequency and direction, which vary slowly and so relax the CFL and Nyquist limits; obstacles, two-way coupling | "very large" domains in real time, no figure | [abstract](https://research-explorer.ista.ac.at/record/134) |
| Jeschke et al. 2020, boundary-aware procedural waves | procedural ocean waves meeting terrain, with particles for breaking, foam and spray | interactive on a commodity PC | [abstract](https://research-explorer.ista.ac.at/record/8766) |
| Unreal Engine's Niagara Fluids | a 2-D shallow-water template for pools, wakes and simple interactions; 3-D FLIP for beaches and rivers, at a high cost | resolution against cost, no figure | search summary of Epic's documentation |

**The pattern across them**: a shallow-water or pipe-model grid where water must go somewhere (a pool, a
river, a flood), and phase-resolved waves on top by another representation (spectra, particles,
wavelets); breaking, spray and foam as particles or a carried layer born where the grid detects a front
it cannot hold. No method read couples a grid's breaking to a foam whose source is its dissipation with
a cost attached.

## 7. A reading for the design, kept apart from the sources

Everything below is this page's reading of the above, written for the design stage; it decides nothing.

### Which of today's closed forms become consequences, and which stay

| today | with a state | why |
|---|---|---|
| the steady channel solve (W120) | **the start and the far field**: the state's initial condition, and what is drawn where no state runs | it is the kinematic/gradually-varied answer the dynamic equations converge to under constant inflow, so it is the state's check too |
| a still body's level over a flooded hollow, the plan's balance | **the start**; a level that moves where the state runs | Fill-Spill-Merge is the steady state of a well-balanced solver under the same inflow |
| the open sea's spectrum, the whitecap cover by wind | **the far field**, and the boundary condition that drives a surf zone's state | no grid holds a sea; the spectrum is where the waves come from |
| the arrival and flux fields, Battjes and Janssen's kept share, the setup | **consequences** inside a surf zone's state: refraction, shoaling's steepening, breaking as bores and the setup come out of the equations | the shallow-water equations carry all three where kh is small; offshore they need dispersion (Boussinesq) or the spectrum's field |
| the ballistic swash (Shen and Meyer), Stockdon's run-up | **consequences**: a wet/dry front on a beach climbing and falling | Shen and Meyer's projectile is the shallow-water equations' own solution at the shore; Stockdon is a field fit to what such fronts do |
| the wet sand's drain (exp(−t / `drain_s`)) | **a consequence**: the ground's store filling and draining at its K | the shore page already names infiltration as the cause |
| the banks' capillary fringe | **stays**: a static height over whatever the water's edge now is | capillarity is the grain's, not the flow's |
| a stream's white by Froude number and slope, the plunge discs, `water_bore_foam` | **consequences**: a foam concentration sourced where the state loses energy (a bore, a jump, a step's foot) and carried by it | the owner's sentence |
| the lace, the threads, the streaks (W152, W157) | **stay**, as how a concentration under a pixel looks | a grid cell is decimetres; the lace is the sub-cell pattern |

### The smallest state for the owner's four things

1. **A source fills down**: depth and velocity per cell, h and h**u** (three numbers), with positivity at
   fronts (the pipe model's scaling, or a positivity-preserving finite volume's draining time).
2. **A dam fills and overflows**: the same three, **well-balanced** so a full pond stands still, and enough
   momentum for the spill over its lip to be the equations' (the diffusion wave does it too; the
   kinematic wave and the local inertial approximation do not drain or do not stand).
3. **The ground absorbs until saturated**: one number per cell, the water the ground there holds, with a
   static capacity (depth times deficit), an effective K (§3) and a capillary term from the bed's
   material (Green and Ampt's form, the loss falling from capillarity's to K and to nothing when the
   store is full). A water table, for gaining reaches, is a second number or a static field.
4. **White water from breaking and turbulence**: a surface concentration φ per cell, sourced by the energy
   the state loses there and carried and decayed by the equation of §5. The loss is what the scheme
   dissipates at a shock (a bore, a jump), or an eddy-viscosity onset of η_t > 0.65 √(g h), or a front
   test like Thürey's; gated by the entrainment speed.

That is **five numbers a cell that change** (h, hu, hv, the ground's store, φ) beside static ones the
terrain and the channels already hold (the bed's height, Manning's n, K, ψ Δθ, the store's capacity).
As 32-bit floats for the flow and 16-bit for the store and the foam, about 16 bytes a cell; with a bed
height of its own, 20 to 24 (*derived*, a starting estimate). For scale: a corridor ten metres wide along
the forest's 36.9 km of solved channel at 0.5 m is about 1.5 million cells, 35 MB at 24 bytes; a
3.5 km beach's 200 m surf zone at 0.5 m is 2.8 million cells, 67 MB (*derived*). Brodtkorb et al.'s
530 Mcells/s on a 2010 GTX 480 would take that surf zone about 5 ms a step; what the RTX 5090 does is
**not measured** and must be before the design leans on it. Since such kernels are memory-bound
(SERGHEI's study), the first estimate to test is the bytes a cell moves a step — its state read, its
neighbours' read, its new state written — times the cells, over the card's bandwidth.

### Questions the design must answer, with the evidence each way

- **Which equations, where.** The full equations are the only ones that hold a jump, a pool's backwater
  and a drying front together and keep a lake at rest; their cost is the CFL step, about one a frame at
  the world's rate on decimetre cells (§1). The diffusion wave is cheaper in a step but its explicit step collapses on flat
  water; the local inertial approximation is cheap and cannot dry; the kinematic wave holds a steep
  stream's routing for long disturbances and cannot pool. A **mix** — kinematic routing along steep
  links, the full equations in pools, at confluences, behind dams and at the shore — is how hydrology
  couples one-dimensional and two-dimensional reaches; the mix's seams are where mass must be counted.
- **Steep ground.** The equations' slope assumption weakens past about a tenth (not read), roll waves are
  physical past Fr 1.5 on Manning friction (read), and the read wet/dry schemes were tested on gentle
  slopes only. A grid over a 35 % step-pool stream at decimetre cells resolves neither the steps' jets
  nor the clasts; there the steady solve's reach-averaged answer plus the steps as sources may be the
  honest state, and the full equations the pools'.
- **The grid and its LOD.** A uniform grid near the eye with the steady solve beyond; nested grids with
  conservative transfer; or channel-aligned one-dimensional cells for long links and two-dimensional
  tiles where water spreads. What crosses a level's edge must conserve mass, or a stream gains or loses
  water at an LOD seam; a tile that leaves the eye's range must hand its water to the far field without a
  jump.
- **Time.** At the world's own rate a dam fills over hours (§2). Whether an author's dam may be filled
  faster (the world rate, which multiplies steps), whether a tile far from the eye steps at a coarser
  clock, and what a load starts from (the steady solve, so nothing needs a spin-up under constant
  inflow) are the design's.
- **The sea.** A grid cannot hold the sea; a surf corridor can, driven at its seaward edge by the
  spectrum's train. Non-dispersive equations break every wave as a bore by the time it reaches the surf,
  which is right in the inner surf and early offshore of it; Boussinesq-type equations break later and
  cost more a cell. Celeris and FUNWAVE show both run interactively, and neither gave a cost that was read.
- **The ground's state across a session.** A store that fills over hours and drains over days (SWMM's 2 to
  14) is state a save carries and a streamed tile keeps; the steady solve's year-mean seepage is the
  far field's.
- **Determinism and the frame.** An explicit finite-volume step in a fixed order is the same bytes twice
  on one device (no atomics in the flux sum); positions on the grid are cell-local (ADR-0053's
  [no absolute position on the GPU](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md)); a
  replay needs the inflows and every author's edit on the world clock.
- **What drawing reads.** Today the mesh and the depth map are built at load; a state means a surface
  that moves, so the mesh's heights and the depth the resolve reads come from the grid each frame, and
  the foam's lace reads φ. Under [11 §11.10](../plan/11-performance-principles.md#1110-absent-capabilities-are-free)
  a scene with no state pays nothing, and a state's pools are made on first use.

## 8. The check that ties a simulated lake to the steady solve (W176)

(2026-11-25, respecified 2026-11-26 after W184's reference first ran the case as first written; to be
built as a case of W184's reference, whose tests may link `channels` to ask it; the module may not.)
**A dynamic solver driven by the steady solve's inflow must settle on the steady solve's level for the
same lake**, so the two never disagree about where a lake stands. The numbers below are *derived* from
the closed forms named, worked by hand and checked by a numerical integration outside the repository.

**Which level.** The steady solve gives a lake of the plan two numbers. The **body's level** is its
spill less `basin_notch_m` whatever the discharge, and its outlet's sill is held 2 cm over it
([channels](../subsystems/channels.md#hollows)): the body stands under its own sill, which no water
leaving it can do. The **outlet's crest control** is what the outlet's profile solves
([channels](../subsystems/channels.md#the-profile)): the sill is a crest where the flow passes critical
depth (Q² T = g A³), and the tranquil profile upstream of it reaches the lake at the sill plus the
critical section's specific energy plus the friction over the crest. **The tie is to the crest
control.** The body's level is reported beside it and is a finding. A state started at it runs no
outlet until the first 2 cm are filled, then comes to full flow with the time constant A E_c / (1.5 Q)
of the reservoir below; for the forest's largest lake (43.6 ha, 105 l/s leaving) through a crest that
**this page assumes** 2 m wide (the plan's sections give no crest width), that is about 0.96 days dry
and then a time constant of about 3.1 days, the deficit (2 cm plus the head, 0.118 m) being 5.7 days
of the inflow. So a state's starting level for a lake with an outlet is the crest control's.

**What the level by hand assumes.** Energy is conserved from the hollow to the critical section: no
loss where the flow leaves the hollow and climbs onto the crest. That is what the steady profile
computes too (its step adds friction, and no entrance loss). It is the right expectation of a fluid and
of a scheme only where the approach is graded; at an abrupt upstand it is neither:

- **A real fluid at a square-edged upstand** separates at the corner. The U.S. Bureau of Reclamation's
  Water Measurement Manual ([chapter 7, weirs](https://www.usbr.gov/tsc/techreferences/mands/wmm/chap07_03.html),
  read; a federal agency's manual) says a thick wall whose head is large against its top's length
  springs from the upstream corner and acts as a sharp-crested weir, and that broad-crested flow wants
  a head between about a twentieth and a half of the crest's length (here 0.19 and 0.065: inside);
  its [ramp flumes](https://www.usbr.gov/tsc/techreferences/mands/wmm/chap08_09.html) (read) rise to the
  sill on a ramp 2 to 3 times the sill's height, 3:1 preferred, with a throat at least 1.5 times the
  greatest head and an approach Froude number under 0.5, and say nothing of why. **How much a square
  edge lowers the discharge coefficient below the ideal was not read**: a paper on it ("Characteristics of
  square-edged and round-nosed broad-crested weirs", *J. Irrig. Drain. Eng.* 114(1), 61, 1988) says, as a search summary gives its abstract, that
  the coefficient depends on the head and the upstream corner's radius and that the square edge needed
  non-hydrostatic pressures treated; Bos's rounded-nose coefficient was reached only through a search
  summary of a copied text, and is not used. **No number for the size is on this page.**
- **A shallow-water scheme at a discontinuous bed** has no unique weak solution: the answer depends on
  how the scheme treats the step, and refining the grid never resolves it (the step stays a step at
  every Δx). Under the first-order hydrostatic reconstruction the face's upstream state is cut to the
  depth over the sill but keeps the deep cell's slow velocity, so the face's flux is the dam-break
  flux of that state: the rarefaction's sonic point, with the Riemann invariant
  u + 2√(g h) carried from the cell, gives c = (u_L + 2√(g H)) / 3 with c³ = g q (*derived*). With
  u_L = q / (0.5 + H) solved together: at q = 0.05 m²/s, c = 0.7886 m/s, u_L = 0.079 m/s, **H =
  0.1333 m, 40 % over E_c**; at q = 0.01, c = 0.4611, u_L = 0.018, **H = 0.0475 m, 46 % over**
  (*derived*; with W184's u_L of 0.084 and 0.019 the same gives 0.1327 and 0.0475). **W184's reference
  measured 0.1315 and 0.0482 m over the sill on the first geometry (a vertical 0.5 m wall), 38 and
  48 % over the head, the same at twice the cell**, while critical flow held on the crest (crest energy
  0.0947 and 0.0322 against 0.0951 and 0.0325): that is this limit, not a fault of the reference.
  Being well-balanced makes the controlling face critical on a flat crest; it says nothing of the
  energy the flow brings to that face.

**The geometry (the asserted case).** x down a slope of 0.1, sill at z = 0, everything 8 m wide so
nothing contracts in plan (a corner in plan is the same trouble as one in elevation): a hollow 8 m
long, its floor at −0.5 for its first 4.02 m and then **a graded approach** rising to the sill; a crest
0.5 m long (L_c) at z = 0; below it a channel 5 m long falling at 0.1 to a free boundary; walls at the
sides and behind. The approach, at a distance x′ upstream of the crest, is
z = −y_r (e^(x′/ℓ) − 1) with y_r = 0.02169 m (the smaller discharge's critical depth) and ℓ = 1.25 m,
down to the floor at x′ = 3.98 m. **The rule it meets**: the bed's rise across a face is a tenth of
the depth over it, y_r plus the depth under the sill, at Δx = 0.125 m (ℓ = 10 Δx), so at the sill a face
rises a tenth of the smaller discharge's critical depth (2.2 mm) and less at Δx / 2; a straight ramp
to the same rule would be 29 m long. Cells of 0.125 m (6,912 that can be wet, the crest four cells
long), and again at 0.0625 m. Manning's n 0.01 in both solvers where the steady solve can be given a
fixed n (below); no infiltration (or a full store), no evaporation; the inflow Q a mass source over the
hollow's first metre, carrying no momentum: W120's lake with no loss, whose outlet carries all it is
fed. Two discharges, **0.4 and 0.08 m³/s over the 8 m**, unit discharges q of 0.05 and 0.01 m²/s.
**The reported case** is the same with the approach removed: the floor flat at −0.5 up to a vertical
wall at the crest.

**The steady solve's resistance.** The profile's default law is Ferguson's on the bed's own D84
([channels](../subsystems/channels.md#the-profile)), and `--resistance manning` names one n on the
command; whether `solve_profile` takes a fixed n through its parameters on a test-built ground is not
established. If it cannot, the reference runs the steady solve's own law over the crest with the same
D84, and the "by hand" row below is widened by that law's friction head at the critical section,
printed by the case; the case says which it used.

**The level by hand** (y_c = (q² / g)^(1/3); E_c = 1.5 y_c over a rectangular crest; the friction over
the crest at most L_c n² V_c² / y_c^(4/3), the critical section's slope over the whole crest, with
**the depth as the hydraulic radius**, as a 2-D solver takes it — an 8 m rectangle's radius gives 1.26
and 1.77 mm, the first geometry's 2 m one 1.34 and 1.81):

| | q = 0.05 m²/s (Q 0.4) | q = 0.01 m²/s (Q 0.08) |
|---|---|---|
| y_c, V_c | 0.06341 m, 0.789 m/s | 0.02169 m, 0.461 m/s |
| E_c, the head over the sill | **0.0951 m** | **0.0325 m** |
| friction over the crest, at most | 1.2 mm | 1.8 mm |
| the lake's level, over the sill | 0.0951 to 0.0964 m | 0.0325 to 0.0343 m |
| the channel's normal depth (Manning, 0.1) | 0.021 m, shooting | 0.008 m, shooting |
| the body's level, under the crest control by | 0.115 m | 0.053 m |
| the vertical wall's first-order limit, over the sill | 0.1333 m (+40 %) | 0.0475 m (+46 %) |

The steady solve's own number is first held to the row "the lake's level" (within a millimetre), so a
disagreement is laid on the right solver.

**The bound, on the graded approach: |η_dyn − η_steady| ≤ max(0.05 E_c, 1 mm)**, 4.8 and 1.6 mm, at Δx
and at Δx / 2, **and the error at Δx / 2 no larger than at Δx**; η_dyn the mean level over the hollow's
flat floor and the last 20 s. **Why that.** On a graded approach both the fluid and the scheme carry
the hollow's energy to the crest, and the scheme's controlling face is critical on the flat crest; what
is left is first-order dissipation where the flow quickens up the ramp and onto the crest, which falls
with the cell, and the two solvers' different friction sums over a crest whose friction is itself
1.3 % to 5.4 % of the head. 5 % of the head is 7.5 % of the discharge (dQ / Q = 1.5 dH / H). It is far
inside every wrong answer the case is for: the body's level misses by 121 % and 161 % of the head; a
kinematic or local inertial solver does not settle; a scheme that treats the bed's rise as a step
reaches the dam-break limit (40 % and 46 %); a leak is caught by the mass check. The crest spans at
least four cells (Δx ≤ L_c / 4), so the critical face is on the crest and not at the drop below it.
**The vertical wall is reported and not asserted**: its level is printed beside the first-order limit
of the table, so a scheme that later holds moving water over a step shows its gain there.

**How long it runs.** The lake is a reservoir over a weir, A dη/dt = Q − C b H^(3/2) with A = 64 m², so
it settles with a time constant A E_c / (1.5 Q), 10 s and 17 s; integrated whole, from the body's level
(2 cm under the sill) it is within 0.1 % of the head after 77 s and 142 s, and from twice the head over
the sill after 68 and 116 s. **The run is 300 s of world time.** The hollow's first seiche has a period
2 L / √(g h) of 6.6 to 7.0 s over the flat 0.5 m floor at the settled levels, and about 9 and 11 s with
the graded approach (the travel time integrated over its depths), which is why the level is a 20 s
mean. At CFL 0.5 the step is about 0.022 s at Δx: some 13,600 steps on 6,912 cells a run, and four times the cells
for twice the steps at Δx / 2.

**What the case asserts**: the steady solve against the hand; the tie on the graded approach, for both
discharges, from both starts (the body's level, and twice the head over the sill), at both cells, the
finer no worse; settled (the level's change over the last time constant under a tenth of the bound,
its range over the last 20 s under the bound); mass (inflow less storage less what leaves through the
free boundary zero to the reference's arithmetic, the last 20 s' outflow Q within 0.5 %); the two
starts within the bound of each other; the level the same across the width within the bound; and the
head following the law, the two heads' ratio 5^(2/3) = 2.924 within the two bounds' sum. It prints,
and does not assert, the vertical wall's levels beside their first-order limits.

**What it must not hide**: the body's level's gap, printed; a tie by tuning (no coefficient of the
case's own, n the same in both solvers and in every other case, no weir law given to the crest); a tie
at one discharge, from one side, on a snapshot, at one cell, with water lost, or on a crest or an
approach the grid does not hold; the vertical wall's result, printed beside its limit; and the ground's
take, switched off by name here and W184's to tie separately.

## The sources, and how far each was read

| source | what is taken | read |
|---|---|---|
| Audusse, Bouchut, Bristeau, Klein, Perthame (2004), hydrostatic reconstruction | named as well-balanced and positive | as Bollermann et al. credit it |
| Banner, Babanin, Young (2000), *J. Phys. Oceanogr.* 30, 3145–3160 | breaking probability against significant steepness: a threshold, near-quadratic past it, r = 0.78 (0.81 with wind and shear); 3–300 m, 5–20 m/s; visual detection | abstract; the threshold's value not read |
| Bates, Horritt, Fewtrell (2010), *J. Hydrology* 387, 33–45 | the local inertial scheme; step ∝ Δx against Δx²; 1–3 orders larger steps; up to 1,120 times faster; instability at n = 0.01 | abstract (Fathom's page) |
| Bollermann, Chen, Kurganov, Noelle (2014), arXiv 1412.3580 | wet/dry fronts in central-upwind schemes; positivity against balance; draining time; CFL 0.5; ε = 10⁻⁹; gentle-slope tests only | read (ar5iv) |
| Brodtkorb, Sætra, Altinakar (2011/2012), *Computers & Fluids* 55, 1–12 | Malpasset, 480,000 cells of 15 m, 4,000 s in 27 s, 530 Mcells/s, GTX 480, single precision | abstract (hgpu) |
| Caviedes-Voullième et al. (2023), SERGHEI-SWE v1.0, *GMD* 16, 977 | first-order augmented Roe scheme, well-balanced and positive with wet/dry, CFL ≤ 0.5, double precision; Malpasset speed-ups A100 6.5, V100 3.4, RTX 3070 2.2 against a CPU node; dry valleys balance badly | read (the HTML article, the parts named) |
| Villalobos, Caviedes-Voullième, Rizzi, Meneses (2025), arXiv 2511.01001 | SERGHEI's kernels memory-bound on A100, H100, MI250X, Intel Max; flux kernels about 40 % of the time | read (the HTML rendering) |
| Callaghan (2018), *J. Phys. Oceanogr.* 48, 2609–2626 | whitecap cover ∝ dissipation, ∝ 1 / plume depth; dissipation ≈ wind input above 12 m/s | abstract |
| Callaghan, Deane, Stokes (2012, 2024) | foam decay 0.2–10.4 s an event, 1.4–4.8 s a period's mean (2012); lab and field alike (2024) | 2012's abstract, from OpenAlex's record (2026-12-22, no licence recorded there); 2024 read as text (2026-12-24, Imperial College London's repository, CC BY 4.0) |
| Chanson (1995), gas transfer at hydraulic jumps; Chanson (2009), dynamic similarity | the speed that takes air in, 0.8 to 1 m/s and 0.5 to 2 m/s | 1995 read as text on the author's page (2026-12-24; © Elsevier Science Ltd, all rights reserved); 2009 a search summary only |
| Lamarre (1993), thesis, MIT and WHOI; Melville, Loewen, Lamarre (1992), in *Breaking Waves*, Springer; Hoque (2002), Toyohashi University of Technology; Blenkinsopp (2007), thesis, Southampton; Blenkinsopp, Chaplin (2007), *Proc. R. Soc. A* 463, 3151–3170; Rojas, Loewen (2010), *J. Geophys. Res.*, doi 10.1029/2009JC005614; Iafrati (2011), *J. Geophys. Res.* 116, C07024 | the share of a breaker's loss that holds air down | secondary readings only (2026-12-22): search extracts, or through a later paper; Lamarre's and Blenkinsopp's hosts refused again (2026-12-24) |
| Hossain (2024), dissertation, Osaka University, doi 10.18910/98795 | the same share, by three bubble models | read as text in the university's archive (2026-12-24); no terms stated in the file |
| Rajaratnam (1967) and Chanson (1993), as a publisher's topic page on air entrainment excerpts them; Chanson, report CH57/05, University of Queensland; Bertola, Wang, Chanson (2018), *J. Fluids Eng.* | a jump's air flux; the inception speed | secondary readings only (2026-12-22) |
| Cummings, Chanson (1999), *Trans. IChemE* 77 A, 159–164; Chanson, Aoki, Hoque (2004), *Chem. Eng. Sci.* 59, 747–758; Falvey, Ervine (1988), "Aeration in jets and high velocity flows", USBR PAP-0527 | the inception speed; a bubble's rise | read as text (2026-12-24): the first two on the author's page, © the Institution of Chemical Engineers and © Elsevier; the third on the bureau's, no notice seen |
| Maxworthy et al. (1996), through Dev, Soundar Jerome, Scolan, Matas (2024), *J. Fluid Mech.* 978, A23; Comolet (1979), through Chanson | a bubble's rise | secondary: Dev et al. read (2026-12-22), Comolet's formula a search extract |
| Monahan, Zietlow (1969), *J. Geophys. Res.* 74(28), 6961–6966, through Wu (2000), *J. Phys. Oceanogr.* 30; Callaghan, Deane, Stokes (2017), *J. Geophys. Res. Oceans*, doi 10.1002/2017JC012809 | foam's decay, fresh against salt; foam against its plume | secondary readings only (2026-12-22): search extracts |
| Ponce (2014), *Fundamentals of Open-Channel Hydraulics*, chapter 3, and his jump calculator's page | the sequent depths (eq. 3-54); the head loss | read (2026-12-22) |
| Chanson, self-aeration on chute and stepped spillways (UQ page) | inception where the boundary layer meets the surface; C_e = 0.9 sin θ; drag reduction table | read |
| Chentanez, Müller (2010), SCA | full shallow water on terrain with wet/dry, particles for what it cannot hold | search summary of the abstract; the page refused the fetch, the PDF did not parse |
| CivilGEO, HEC-RAS 2D equation sets | nothing now: the first pass's reading of it (the diffusion wave for dam-break inundation) is corrected by the manual | read (secondary); superseded by the manual |
| HEC-RAS 2D User's Manual and Hydraulic Reference Manual (USACE Hydrologic Engineering Center, online, latest) | the three equation sets and the cases for the full equations; implicit finite volume, θ 1.0 (0.5–1.0), tolerances 0.01 ft, 20 iterations; Courant targets and maxima 1/3, 1/1, 2/5; sub-grid cell and face tables, 5–7 cells across a channel; wetting and drying as stated | read (the five User's Manual pages named in §1, and the reference manual's 2D page for its text; its equations did not reach as text and are not taken); a federal agency's pages with the centre's copyright line, terms of use not read |
| Cozzolino et al. (2019), *Adv. Water Res.*, arXiv 1904.12564 | local inertia: shock at moving fronts, no drying, no solution for some problems, energy not conserved | abstract |
| de Almeida, Bates (2013), *WRR* 49 | local inertia good for Fr < 0.5 | search summary only |
| Denlinger, O'Connell (2008); Maranzoni, Tomirotti (2022) | the slope limit of the hydrostatic equations | search summaries only; on 2026-12-01 (W194) Maranzoni and Tomirotti's abstract and Costabile and Maranzoni's (2026) read, Denlinger and O'Connell not reached ([water_state](../subsystems/water_state.md#the-mixed-tier-held-to-one-forest-stream-w194)) |
| FUNWAVE-TVD documentation, "Wave breaking, roller and undertow" | Tonelli–Petti's 0.8 switch; Kennedy et al.'s eddy viscosity (δ_b 1.2, C 0.65/0.15, 0.45/0.35); Schäffer et al.'s roller (20°, 0.1638, 1.3 √(g h)) | read |
| Game Developer, Planet Coaster 2's water (2024) | pipe model on 1 m cells, CPU SIMD; GPU shallow water with a carried foam layer | read |
| Bradley, Peterka (1955), "Research Study on Stilling Basins, Energy Dissipators, and Associated Appurtenances", progress report II, USBR Hydraulic Laboratory Report Hyd-399 | the jump's classes by Fr₁, their losses and the depth ratio (section 1, fig. 5) | read (2026-12-23, a scan's own text); a federal agency's report, no copyright notice seen |
| Ravi, Williams (1998), *Estimation of Infiltration Rate in the Vadose Zone: Compilation of Simple Mathematical Models*, vol. I, EPA/600/R-97/128a | Kostiakov, Horton, Mezencev (§3), Green–Ampt (§4) and its K, an effective one, about half the saturated, for the air the wetted soil keeps (§4.3, after Bouwer 1966; W415), Richards, Philip (§5) | read in part (2026-12-23, T451: the report's text, its first 100,000 characters of 288,788); no copyright statement in that part; Bouwer not opened |
| Green, Ampt (1911), "Studies on Soil Physics, part I", *J. Agric. Sci.* 4(1), 1–24 (Zenodo record 1625968) | the sharp front and its integral (§11) | read (2026-12-23, a scan's own text); CC0 on the record |
| An encyclopaedia's articles on the hydraulic jump, sorptivity, infiltration and Langmuir circulation | only what no primary was opened for: the jump's length range, Philip's short times, Richards' convergence, windrows 1–300 m apart and their breaking up; and Green and Ampt's K as the saturated one, which the report above has otherwise (§3); none pins anything | read (2026-11-24); CC BY-SA 4.0 |
| Jeschke et al. (2018), *ACM TOG* 37(4); (2020), *CGF* 39(8) | wavelets; boundary-aware procedural waves with particles | abstracts |
| Kass, Miller (1990); O'Brien, Hodgins (1995); Mei, Decaudin, Hu (2007); Štava et al. (2008) | the height-field and pipe models | Mei et al.'s abstract and slides' text; the rest named only, their PDFs did not parse |
| Kurganov, Petrova (2007), *Comm. Math. Sci.* 5 | well-balanced, positivity-preserving central-upwind | search summary of the abstract; read through Bollermann et al. |
| lisyarus, "Simulating water over terrain" | the pipe model's equations and limits as implemented | read (secondary) |
| Ponce, Li, Simons (1978), online version; Ponce's diffusion-wave and Vedernikov pages | kinematic ≥ 171, diffusion ≥ 30; Vedernikov, F_ns 2 (Chézy) and 1.5 (Manning) | read |
| Rawls, Brakensiek, Miller (1983), *J. Hydraulic Eng.* 109(1), 62–70 | nothing directly: its table only through the two manuals below | not read (a scanned PDF that did not parse; the abstract as a search summary only); ASCE copyright |
| Rawls et al. (1993), as TxDOT's hydraulic design manual's Table 4-27 cites it | θ_s and θ_e with ranges, ψ, the saturated K by texture | read (secondary, the table whole); no licence stated |
| Rawls et al. (1983), as a SWMM help page cites it | ψ, porosity, a K by texture (saturated by its own label, read here as the effective one; §3); Horton's guidance | read (secondary, the table whole); no licence stated; its citation joins the 1983 paper to the 1982 one |
| Rawls, Brakensiek, Saxton (1982), *Trans. ASAE* 25(5), 1316 | nothing: its saturated conductivities not reached | not read |
| Clapp, Hornberger (1978) via Dingman (2002), CSDMS's TopoFlow page | the spread of an air-entry head within a texture, as large as its mean | read (secondary); no licence stated |
| Tavakkol, Lynett (2017), Celeris | Boussinesq on the GPU, faster than real time | abstracts (arXiv, ICCE) |
| Thürey, Müller-Fischer, Schirm, Gross (2007) via US 8,204,725 | breaking-front detection and sheets | read (the patent) |
| USBR, "Groundwater basics: interaction with rivers" | gaining, losing, connected, disconnected; the mound | read |
| van Sebille et al. (2020), "The physical oceanography of the transport of floating marine debris", *Environ. Res. Lett.* 15, 023003, §4.7 | windrows of foam at convergence zones, along the wind, above 3–5 m/s, within 15–20 minutes | read (2026-12-23, Oxford's copy); CC BY |
| NOAA Office of Response and Restoration (2016), *Open Water Oil Identification Job Aid*, version 3 | the windrows' spacing and the wind they start at | read (2026-12-23); a federal agency's guide, no licence line read |
| U.S. Bureau of Reclamation, Water Measurement Manual, chapter 7 (weirs) and chapter 8 (ramp flumes) | a thick wall springs from its corner; broad-crested flow at a head 1/20 to 1/2 of the crest; a ramp 2–3 × the sill's height, 3:1 preferred, a throat ≥ 1.5 × the head, approach Froude < 0.5 | read (the two pages); a federal agency's manual |
| "Characteristics of square-edged and round-nosed broad-crested weirs", *J. Irrig. Drain. Eng.* 114(1), 61 (1988) | nothing: the square edge's coefficient depends on head and corner radius | search summary of the abstract only, not read |
| U.S. Bureau of Reclamation, Water Measurement Manual, chapter 7, §§9 and 10, and table A7-3 | Francis's C, 3.33 in feet and seconds for a thin plate, against the ideal crest's 3.09 ft^½/s (*derived*, §2) | read (2026-12-23); a federal agency's manual |
| Yuksel, House, Keyser (2007), wave particles | method, limits, the boat scene's cost | read (project page) |
| Not read at all | the USGS circular on ground and surface water (refused), Lamarre's thesis and Lamarre and Melville (1991), Melville, Loewen and Lamarre (1992), Schäffer et al.'s decay rule, Lane (1983) and the Walnut Gulch losses, Yu et al. (2009), From Dust, Timberborn's developers' article, Bear's (1972) conductivity table, Leibovich's review of Langmuir circulation (1983: refused) | — |
