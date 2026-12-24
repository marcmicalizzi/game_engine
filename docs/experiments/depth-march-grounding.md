# A ray marched through the frame's own depth: what it can answer, and the water's first use of it (R462)

(2026-12-24, roadmap R462. Read and designed, and the first stage **built, its cases without a device green; nothing drawn or timed on a card**. What the table marks owed is filled from the first run on one.) Where the resolve traces no rays, the water reflects the sky and nothing standing round it ([water](../subsystems/water.md#reflections-without-rays)). The frame itself holds the nearest surface of every pixel, and a mirrored view may be walked through that.

## What was read

| Source | Read | Terms, as stated |
|---|---|---|
| M. McGuire, M. Mara, "Efficient GPU Screen-Space Ray Tracing", Journal of Computer Graphics Techniques 3(4), 73–85, 2014, jcgt.org | whole | CC BY-ND 3.0 |
| J. Somerville Roberts, "Screen Space Reflections (SSR)", a student's course report, on its author's own page | whole | none stated |

Methods and figures are taken from them and cited; no listing of either is followed. Papers on skipping empty space through a depth pyramid, and on holding more than one depth a pixel, are known to exist and could not be read (too large for the reader, or the host did not answer), so nothing here rests on one.

**The walk is on the screen.** Even steps in space read some pixels many times and skip others, as perspective has it. McGuire and Mara step evenly in pixels: a point's homogeneous coordinates over w, and 1 / w itself, are affine along the ray's image, so each step's depth is exact and no pixel is read twice.

**A depth says where a surface starts.** They treat a sample as a slab of a stated thickness, chosen to suit the scene's objects, and note that a very large one is reasonable over a single layer. Too thin, and a surface seen at a grazing angle is stepped through; too thick, and a thing the ray passes behind is taken for what it meets. The report shows strips where few steps meet a large thickness, and thin things missed where the steps are few. It halves a coarse crossing down, and shows what that mends; McGuire and Mara name the same refinement as open to whoever steps more than a pixel at a time. They would step more than a pixel for rough surfaces only, where detail hides it, so on still water, with a path longer than its steps, bands are the first thing to look for.

**Where it has no answer**, by both: what another surface hides, what lies outside the picture, and rays that come back towards the camera. McGuire and Mara fall back to an environment map or to another structure, and advise a guard band round the picture. The report falls back to the surface's own colour and fades by the distance from the picture's middle, in a form that reaches zero at the corners and only a half at the middle of a side, so it is not used.

**What is met is shaded for the ray.** The report shades the met surface again and does not read its lit colour, since the surface is seen from another place. This page comes to the same below, for a second reason.

**What it cost them.** Rippled water's reflections took 2 ms at 1920x1080 on a GeForce GTX 650M; 25 steps at every pixel of that size 1.2 ms on a GeForce Titan and 6.4 ms on the 650M, and 25 is what they call the least for a reasonable picture. The report's time is a line in the steps. None of these is a figure for this renderer, whose march is followed by a surface's whole shading.

## What the frame holds when the water is shaded

| | In the frame | For the march |
|---|---|---|
| The visibility buffer, u64 a pixel, reversed depth over an id | whole before the resolve; the resolve already declares it read | the depth it walks and the id it ends on |
| The pyramid of the farthest depth | only with occlusion culling | the wrong bound: skipping empty space needs the **nearest** depth of a block |
| The sun's shadow maps | whole before the resolve | the met surface's sunlight |
| The lit colour of the far shore | **nowhere**: the resolve is one draw a class that writes encoded, dithered colour | nothing to read |

So the march needs no pass, no buffer and no change of the frame's order, and it cannot read a lit pixel. What stands in is the met pixel's surface, shaded a second time towards the water by the function a traced hit is shaded by. It is right where a read is not: the light a surface sends to the water and not to the eye.

**What is shaded twice.** The far shore's surface is shaded once in its own pixel, and again in every water pixel whose walk meets it: its triangle fetched and rebuilt, its material's textures read, the sun with the shadow maps, the ambient and the air between. That stands for this first form. It is dearer than a read of colour and **no figure for it exists yet**: it goes in the table under [Owed](#owed) when the switch first flies.

**Where the code is.** In four modules of its own, the untraced water modules' source with one define more (`RESOLVE_WATER_MARCH`), drawn with only while the switch is on. Every other module, the untraced water ones included, is the bytes it was. A constant the driver folds would have left those longer for everyone.

What the four cost the build, each compiled alone in `msvc-debug` with other builds beside it (2026-12-24), against the module without the walk:

| `visibility_resolve_water…` | slangc's peak, MiB | seconds | SPIR-V, bytes | without the walk, bytes |
|---|---:|---:|---:|---:|
| `_march` | 901 | 36.0 | 4,498,832 | 3,116,560 |
| `_stochastic_march` | 933 | 38.6 | 4,735,648 | 3,175,840 |
| `_terrain_march` | 1,381 | 68.0 | 6,163,040 | 4,025,712 |
| `_terrain_stochastic_march` | 1,382 | 78.1 | 6,399,636 | 4,084,772 |

The march is half as much again: the second surface's shading, written out wherever water is shaded.

## What is chosen

- **Steps**: samples even in pixels, no more than the path has pixels. The default is 0, off; 32 is the first value to try, over the paper's 25.
- **A crossing** is a step from in front of the picture's surface to behind it, halved to one pixel.
- **What counts as met.** At that pixel the ray stands behind the surface by a gap of view depth. The ray's own change of view depth over a pixel, its walk, is what the pixel cannot resolve, so a gap up to it is a hit whole. The belief falls in a line to nothing at two walks and the stated thickness, 0.1 m. Past that the ray went behind, and the walk goes on. The rule scales with distance by itself; the 0.1 m is a choice and is the picture's to judge.
- **Which side.** The frame holds the side turned to the eye. A ray that comes at the other side has no answer, and the belief falls in a line where the ray runs along the surface.
- **The border**: the belief falls to nothing over the last tenth of the picture's width and height. The tenth is a choice; neither source gives a figure.
- **The same pixel, the same answer**: no random start, since the tier has no accumulation to gather one. A step longer than a pixel may show as bands, which the pictures have to say.

### Leaving the water

The surface the ray leaves is in the depth too, one value at each pixel's centre. The ray's point over a pixel may lie half a pixel nearer the horizon than that centre, so close to its start it is behind the water it left. The picture's half pixel is a height at the ray's view depth w of h = e w, with e half a pixel's slope; the ray, climbing r a metre, is clear of it from r t = e (w0 + w' t) on, which gives the distance the walk begins at. A ray that climbs less than e w' never clears it and takes the sky. A view reflected in level water clears it after one row; one that a wave has tilted down, later. (This page's arithmetic.)

## What it leaves

A thing thinner than a step can be stepped over, and the sky shows: missing, never wrong. A leaf seen from its other side is refused. The first crossing the march believes and the facing refuses ends the walk. Nothing dims the belief at the reach's end, 4 km, which open ground rarely meets. On a sloping stretch of river the mirrored view may run into the water it left: the facing refuses the water's own surface, and what stands past it is lost to the sky.

**A smooth solid surface** needs the same call in the untraced modules' own surfaces, and a start clear of a surface that is not level: the rule above is for level water. **A rough one** needs its lobe: many rays and something to gather them over frames, or a blurred lit colour by roughness, which the frame does not have. **What is behind the camera or out of the picture** needs a second view, a mirrored one for a level lake or a set of probes. **A long path at few steps** wants a pyramid of the nearest depth.

## Owed

| | At 3840x2160, no ray queries, accumulation off |
|---|---|
| The resolve, off / 32 steps | owed |
| **The met surface's second shading**: what is left of the difference once the walk's part, read from 8, 32 and 64 steps, is taken out | owed |
| The far shore in a lake, off / on | owed |
| The largest step of the belief along the picture's border | owed |
