# The resolve in passes: which rays hold its state, and the sun's shadow in a pass of its own (R283, 2026-11-30)

**In four lines.** <!-- SUMMARY -->

The question comes from [where the frame waits on the card](frame-waits-on-the-card.md#8-the-labelled-capture-and-the-resolves-cap-r219-stage-2-2026-11-30-1639-to-1714): on the forest's standing pose at the owner's settings the resolve is 10.2 ms of an 18 ms frame at 21 % of the SMs' warp slots and 15 % issue, because its pipeline takes 168 registers a thread and an SM's 65,536 hold twelve such warps of 48. This row asks two things: **which of the resolve's ray consumers holds those registers**, read off the driver's own count with each consumer taken out at the pipeline's compile, and **what the first of them returns when it moves into a pass of its own**, the sun's shadow ray.

## What was read first

- **Laine, Karras and Aila 2013, "Megakernels considered harmful: wavefront path tracing on GPUs"** (High-Performance Graphics 2013; NVIDIA Research's publication page). Read: the publication page's abstract. The paper's own text was **not read** (the PDF could not be opened as text here), so none of its figures is used. What the abstract says: porting a large program into one equally large GPU kernel is generally not a good approach; divergent control flow costs under SIMT; **high register usage reduces the latency hiding a GPU needs to cover its memory system**; and a wavefront formulation — the work split into small kernels with queues between them — suits scenes with several expensive materials much better. The resolve is that shape: one fragment shader that decodes, reconstructs, samples the material, shades the sun, the lights, the sky, the water and its reflections, and asks every ray inline.
- **NVIDIA, "Best Practices for Using NVIDIA RTX Ray Tracing (Updated)"** (NVIDIA Technical Blog, J. Sjoholm, 2022-07-25). Read. Three of its points are this row's: variables initialized before a trace and used after it are **live state** the GPU must keep across it, and it recommends keeping that small; for inline ray queries **the query object itself holds traversal state in registers**, and variables live across the query may take more; and **"complex user code may limit occupancy sooner than usual"** with ray queries, so the register consumption of a query's shader is to be watched. It gives no figure for what a split returns; it says to profile.

So the published case is qualitative: a large inline-tracing shader holds its state across its queries and that state sets its occupancy. What it costs on this card is the ladder below, and what moving one query out returns is the pass after it.

## The diagnostic mask and the sun pass (how the rungs are built)

One specialization constant of the resolve's family, `gfx::k_spec_resolve_diagnose` (id 283; `visibility_resolve.slang`), 0 in every pipeline unless a tunable sets it on the resolve's:

| bit | what is taken out at the driver's compile | set by |
|---|---|---|
| 1 | every sun shadow ray (`shadow_ray_blocked` for the sun bit, and the far field's sun ray): lit | `renderer.resolve.diagnose` |
| 2 | every light's shadow ray: lit | the same |
| 4 | every reflection, refraction and through ray (`trace_hit_in`): meets nothing | the same |
| 8 | the pixel's own sun query (the shaded picture's and the shadow view's): read from the sun pass's mask | `renderer.shadow.sun_pass` |
| 16 | (the sun pass's own pipeline only) the resolve it feeds shades water by the water's model: the pass skips water pixels | the renderer |

Bits 1, 2 and 4 draw **a wrong picture by design**: they exist so the driver's register count can say what each consumer holds, and a flight under them is a measurement, never a picture. A constant and not a flag in `shadow_flags`, because a run-time flag removes nothing from the allocation: the driver allocates for the largest path the program can take, and only a constant makes a path dead before it allocates. With the word 0 no constant is set on any pipeline, so the specialization is main's; the module's SPIR-V carries one more `OpSpecConstant` and the code that reads it, which the driver folds away.

<!-- LADDER -->

## The sun pass

**What it is.** `sun_pass_main` in `resolve_half_sun.slang`, beside the half pass (R126) whose rule it applies at every pixel: a compute pass after the frame's visibility is final and its top-level structure built, before the resolve, a thread a pixel in rows of 32 (`gfx::k_sun_pass_rows` rows a workgroup). A thread decodes its pixel's id, rebuilds the point and the geometric normal at the pixel's centre with the resolve's own `reconstruct_screen`, takes the same offset (`ray_offset`), the same side for a foliage sheet (`ray_side`), the same cross-fade hash (`g_fade_pixel`), and asks the same `shadow_ray_blocked`, so the same flags, masks, micromaps, proxy and solid-by-distance rule. The row's 32 answers are or-ed into a word in group memory and its first thread writes the word: **a bit a pixel**, 1 blocked, in rows of `(width + 31) / 32` words — 1.04 MB a 3840 × 2160 view, where the half pass's buffer already held a word a 2×2 block (2.07 MB), so nothing more is kept resident: the mask is written into that buffer (`ResolveParams::half_sun`), sized for the larger of the two, and the half pass stands aside on a frame that runs the sun pass. A bit and not a byte because a ray's answer is 0 or 1, and the maps' fraction and the hybrid's blend are the resolve's own arithmetic on the surface it already has; the pass answers the ray alone.

**Which pixels it asks for.** Every pixel the resolve could ask the sun for, and the resolve reads the bit only where it asks: a covered, non-empty pixel of the shaded picture or the shadow view, with the sun's bit, a scene, and a ray in its query (not the cascades alone, and not past the hybrid's band, where the maps answer it whole); not a water pixel where the resolve shades water by the water's model, which asks its own rays (bit 16, on the pass's pipeline where the scene has water). The resolve asks the sun where the **shading** normal faces it, and the shading normal is only known after the material is sampled — a normal map, a layered ground's normal, the ground's detail. The pass does not sample the material: it proves a pixel will not ask only where nothing can turn the normal (no normal map, no layered ground, no ground detail, not foliage, whose sheet takes the sun from either side), by the interpolated normal turned to the triangle's side exactly as the resolve turns it, and traces every other pixel. A pixel it does not ask for reads 0, which the resolve never reads.

**In the resolve.** The two places that ask the pixel's own sun — the shaded picture's and the shadow view's — call `shadow_visibility_given` with `given` from the constant's sun-pass bit: under it the bit is read and no ray is asked, and the specialization removes the call to `shadow_ray_blocked` there at the driver's compile. Every other sun ray stays inline: the water's (its surface, its floor through the refraction, the low tier and the white water), a reflection's hit (`shade_hit`), the far field's and the measurement channel's (mode 11). The lights' rays, the reflections' and the refractions' stay too; they are the next legs.

**Settings, one by one.**
- Three views (the surround): a dispatch a view, each into its own block of the buffer (`ViewTarget::half_offset`), each reading its own view's resolve block.
- `--raster hw`, `sw`, the vertex path, the ray path, with `--shadows rt`: the pass reads the visibility buffer and the pair tables, which every path writes the same; the case below runs the mesh and vertex paths.
- The cascades' tier (`--shadows csm`, no ray queries): no pass, nothing changed; the switch is refused with one log line ("sun pass refused: this resolve traces no sun ray"), as on the direct path.
- The hybrid (rays near, maps far): the pass traces where the hybrid's weight is under 1 and the resolve blends with the maps as before.
- Solid past a distance and in the side columns (R139): the same `sun_casters_solid` from the same origin and pixel.
- A deformed caster: the top-level structure is the frame's, built before both; a deformed receiver is rebuilt from the pool's block through the pair-to-entry table, as the half pass and the resolve do.
- The sward's contact shadow (G249): the resolve multiplies the visibility by `sward_contact` after it is read, as before.
- R272's witness: reads the resolve's output, unchanged.
- **A Panini view** samples its source at a point off the pixel's centre, which the pass cannot know; its pixels take the answer at the source pixel's centre. That is a difference from the inline ray, under a Panini layout only, and it is not refused yet: a row of its own if the switch becomes a default.
- **The resolve's counting word** (`renderer.resolve.stop_after` with the count bit, R115) counts the sun ray's candidates inside the resolve; under the switch the resolve asks no sun ray, so it counts none.

<!-- PASS -->

## The pairs

<!-- PAIRS -->

## What this does not cover, and the next legs

<!-- NEXT -->
