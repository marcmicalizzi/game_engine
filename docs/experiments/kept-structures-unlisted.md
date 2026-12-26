# Kept structures out of the traced lists: who reads an entry (R435, 2026-12-22)

**In three lines.** Under traced primaries the cull lists the clusters it keeps of an instance whose structure is kept between frames, and by reading, no pass that makes the picture needs one of those entries. One word written beside an entry, the cross-fade's, is read by the rays, and for a kept instance its flag answers instead (R438). The switch is built and its cases are green with no device and on a card, where it moved no pixel (2026-12-23); nothing here has been measured: this page is the reading the switch rests on, and what a flight has to say before its default moves.

The switch and what it does are on [renderer](../subsystems/renderer.md#a-kept-structures-instance-leaves-the-traced-lists).

## The question and the numbers it came from

A rigid distance form's structures are built once ([renderer](../subsystems/renderer.md#static-structures-for-rigid-forms), R94). The top level names them by the instance's flag, `gfx::k_instance_static_rt`, whatever the cull said, and the records pass drops the form's entries before it counts them. So are the entries made for nothing?

Two held measurements bound what leaving them out could return. Neither is a saving.

- **How many entries**: [the static forms' page](rt-static-forms-2026-10-25.md), 2026-10-25, the clearing at 11520×2160 under traced primaries and shadows: 1,194,040 visible pairs, 110,282 structures wanted, so 1,083,758 entries (91 %) were kept forms'. The machine was shared: 28 % of the processors in other hands at the start and 30 % at the end. The run had no shadow casters and the resident cluster cache did not exist yet, so today's share is not known.
- **How much time they are part of**: [where the frame waits](frame-waits-on-the-card.md#f1-the-standing-pose-1520-the-base), 2026-11-30, the forest's standing pose at 3840×2160: `cull` 0.13 ms and `rt_records` 0.26 of an 18.43 ms span, the processors 17 % busy at the start and 27 % at the end, the card 7 % and 5 % busy with others' work. So 0.39 ms is a ceiling for that pose, and the kept forms' part of it was not recorded.

## Who reads an entry

Read from the shaders outward: every shader that takes the visible list, the pair-to-entry table, the draw arguments or the fade table, then the CPU's readers. The frame is `--raster rt --shadows rt` with the bounce.

| reader | of a kept instance |
|---|---|
| the records chain's bucketing (`clas_records.slang`, `records_main`) | loaded and dropped before it is counted, drawn or caster |
| its emit passes and the hit table | only records that were counted |
| `pair_fading`, in the emit pass (a micromap's record in a fading frame) | reads the pair's fade word itself, but only for a record it emits: **safe while a kept instance has no record** |
| the top level (`tlas_references.slang`) | none: the mesh's static address |
| the deformed-vertex pool (`deform_alloc.slang`, `deform.slang`) | loaded and dropped: a form is rigid and asks for no block |
| the drawn-only rasterizer (`cluster_mesh_drawn_only.slang`, `renderer.trace.raster_drawn_only`, off) | draws from the camera's run into the traced picture, but takes only untraced instances with no kept structure (`drawn_only_instance`): **safe while that test excludes the flag** |
| a hit of the primary rays and their second look, a shadow ray, the bounce, a reflection, a refraction, the path tracer (`hit_visible_entry`, `hit_pair`) | none: the flag is asked first and the hit names the cluster within its mesh |
| the resolve, the half and sun passes, the classes, the water's reflection pass (`water_reflect_pass.slang`, R380, off), the motion pass | none: a pixel's pair through the scene's pair table, which a dynamic scene always has; an entry only for a deformed instance's block |
| the captures (color, ids, depth, normals) | none: from the pixel's pair |
| occlusion's second pass and its flags, the Hi-Z, the pages' marks | not run or not written in a frame that keeps structures |
| **the cross-fade's word of the pair** (`ray_fade_keeps`: the primary, shadow, bounce and hit loops over alpha-tested clusters) | none, since R438: the flag is asked first. The word is not an entry, but the cull writes it on the thread that lists the entry, so with the switch on nobody writes it |
| the censuses (`--census`, `renderer.rt.census_coverage`) | read: a diagnostic of what was listed |
| the counts: visible pairs and casters in the records, the summaries and `--world-handover`, and the runs' high-water mark | count it |

The picture's rasterizers, the software rasterizer and the cascades do need the entries, which is why the switch is off wherever the primary rays are not traced.

## The fade word

For a kept instance the word can say one thing. The frontier's own error is 0 and its parent's is terminal, so its two splits are 0 and 1 at any distance, threshold and band, and every pixel is kept (`distance forms: at a kept form's fixed cut the fade word keeps every pixel`). `ray_fade_keeps` (alpha_mask.slang) answers from the flag, and every ray loop over masked candidates calls it in place of `fade_keeps`; the rasterizers do not, since a cluster they draw was listed.

**The switch stands on that answer.** Reading the table for a kept instance was a fault without the switch too: the table is made and never cleared, and a kept structure holds clusters no view listed (R438, [the cross-fade](../subsystems/renderer.md#the-cross-fade)). There it can show only where a cluster went unlisted; with the switch on every kept cluster is, so a loop that asked the table would drop or dither whatever stale word it found, in plain view. The answer is therefore under no constant, and the switch changes no ray: it is on or off, and what it changes is the lists alone.

- **The micromaps hide most of such a mistake**, since a triangle one covers never reaches a loop. It is whole with them off or on a device without them, so the cases that look for it turn them off.
- **The memory hides or shows it by chance.** Fresh memory is often zeros, and a zero word keeps nothing, but nothing promises them. `fade word: a kept form left out of the traced lists draws as it does in them` fills the table before its first frame.

## What can go wrong when it is on

- **Within a frame, nothing falls back.** The flag is written by the CPU alone, with the instance's slot, and every pass of a frame reads the same record, so an instance is flagged and has its static address, or is listed. Kept structures live as long as the scene. The resident cache does evict, and its instances stay listed.
- **The lists' runs have less slack.** They are sized by the fullest run seen ([renderer](../subsystems/renderer.md#the-visible-lists-runs-are-sized-by-the-frame)), so with the kept entries gone they shrink to the rest. When many instances return at once (tiles handed inward to full meshes, a camera cut) a run that would have held them can fill, and a full run drops pairs, which is a hole until the growth lands a few frames later. `runs.drops_total` in the summary counts them.

## What decides the default

A flight, not a count: `msvc-release` offscreen at 3840×2160 under traced primaries and shadows with the bounce, no upscaling and no accumulation, the switch off and on, alternated three times in one lease on a quiet machine. The streamed forest on its path, a forest walk, and the static world as the control, which keeps nothing.

Read: the `cull` and `rt records` zones together, the trace, the resolve and the frame; visible pairs; ids and colors at the path's markers; `runs.drops_total`. A change counts past both 3 % and 0.02 ms in all three rounds.

- An id or a color differs between off and on, or on drops pairs where off drops none: the switch stays off and the cause is found.
- The two zones fall past that floor on the forest and nothing else rises: on becomes the default.
- They do not: it stays off, and the kept forms' measured share of the entries is written here.
