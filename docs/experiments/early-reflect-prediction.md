# The early compile predicts the reflecting constant (R263)

Roadmap R263 (the forest proof of concept's need 186; R253's item). The page for the decision and
its costs; the behaviour is on [renderer](../subsystems/renderer.md) ("Reflections on smooth
surfaces", the paragraph on the early compile) and the API in `systems/renderer/early_pipelines.h`.

## What was measured

Since the mirror rays (R71) the resolve's family sets `k_scene_reflect` (specialization constant
71) where one material row of the load passes `gfx::material_reflects`: a material of the surface
class whose roughness factor times the least its roughness map gives at the level nearest 32 x 32
(`gfx::set_may_reflect`, found in `gpu_scene_textures.cpp` from the built chain) is under
`k_reflect_roughness_end`. The early compile's worker read the mesh files for every other fact of
the key and left this one false, so a scene with one such material started the right module with
the wrong constant, and the renderer's creation threw it away and compiled the largest module again
on the load's own thread. On the forest's world (binaries 512f229c, 3840 x 2160) every load
mismatched ("differs in reflect"), and the first load on new binaries spent 338 s of one thread in
`renderer` / `pipelines` on `visibility_resolve_rt_water_terrain_stochastic` before its first
frame, its trace 986 s against 624 s; with the driver's cache warm it costs nothing, so it lands on
the first load after every change of binaries. The forest staging's materials hold none that may
reflect, which is why the join's staging loads showed no mismatch.

## Where the answer can be known before the load reads an image

| Where | What it costs | Why not, or why |
|---|---|---|
| The load's pass moved to the worker | the worker would build the generated meshes and hash every image before it compiles: the load itself | the worker's job is to start minutes earlier, not to repeat the load |
| The least kept with the built texture, keyed by its `.tex` key (the brief's starting form) | one small entry per roughness map; the worker must name each map's key | the worker cannot name the keys: a generated mesh's maps are its generator's (its container's key is the generator's inputs, its maps' options the part's UV edges, the scene's caps and classes move them), and an image named by path has no key until the load hashes it |
| The least keyed by the source image's bytes | the worker would need each image's identity (a pack's from its index, any other file read) | the least is the built chain's, which depends on the options, so two writers of one source could write two values and the prediction and the load could disagree |
| **The load's own answer, recorded per mesh file** (chosen) | one record per scene load at most (the first mesh that may reflect), a listing of one directory and one small read on the next load | the answer is `gfx::material_reflects` itself, so the two cannot disagree for the same bytes; the worker can name every mesh file it reads, and a recipe handed by its exact path by its bytes; right after one wrong load in either direction (below) |

**The record.** `<ddc>/early/reflect/<16 hex>.txt`, the hash of the mesh's path as the scene names
it (normalized), holding a format line and the identity of the mesh file's bytes as the worker reads
them: a container's header (which holds the hash of every byte after it), a `.glb`'s head and JSON
chunk, a `.gltf` or a generator's file whole, a handed recipe's bytes. The load writes it for the
first mesh, in the scene's order, one of whose material rows may reflect (`record_reflecting_mesh`,
from `GpuScene::create` where the scene's count is taken), unless the same bytes are there: the
worker stops at the first file that says so, so one is enough. Two processes writing the same
record write the same bytes (the content is a function of the file alone), through
`io::write_file_atomic`, so a reader sees one whole record or none. A load with no derived-data
root reads and writes none.

**What a stale record does.** A record whose identity is not the file's now is not taken, and the
next load that finds the mesh reflects writes it again. What the identity cannot see — a roughness
image named by path and repainted under the same JSON (a glTF's sibling, a container's image paths),
a `.glb`'s embedded map re-encoded to the same length, the material pack under a generator's file, a
recipe's own sets, the content-class sidecars and view policy, a binary whose generator makes other
materials from the same file, `k_reflect_roughness_end`, a device that uploads the maps decoded
rather than built — can make the load's answer change with the identity unchanged. **Each is wrong
once, in either direction, then mended**:

- *now true* (the record is missing): the load mismatches once and writes the record; the next is
  right.
- *now false* (the record says `reflect`): the worker keeps the record that said it
  (`EarlyPipelines::Stats::reflect_record`), and when the renderer asks with `reflect` false,
  `take()` removes that record (best effort; a failure is a line at INFO and nothing else). The
  load it misled compiles twice; the next guesses from the file again and is right. Left in place,
  such a record would have made every later load mismatch, the forest's 338 s on the first load
  after every change of binaries, for good. `early_pipelines_tests.cpp` holds it on a device
  ("a reflect record a repainted map made wrong misleads one load": one mismatch and the record
  gone, then taken with `reflect` false and nothing mismatched).

A wrong prediction is one more compile, never a wrong picture: the renderer's creation asks with the
load's own flag and makes its own pipeline when the keys differ. A setting that changes the answer
from one run to the next (two view policies over one smooth material) would flip the record each
time, one compile a flip.

**Which mesh is recorded.** The first one, in the scene's order, that may reflect **and that the
worker can confirm**: a recipe the load found by its path's end (`handed_recipe`) is passed over,
since the worker names handed recipes by their exact path, as is a file of no kind the worker reads,
so a later mesh it can confirm is the one recorded.

**What is hashed, and when.** The worker hashes a handed recipe's bytes only when a listed record
names it (`reflect_records_of` lists the records' directory first): a load with no record hashes
none. The load hashes the bytes of each recipe handed by its exact path once, beside the build that
already read them, under a derived-data root only (with `--no-cache`, none): N hashes for N such
meshes whether anything reflects or not, each over a recipe's few hundred bytes. It is not zero
because the record is written from `GpuScene::create`, which holds the loaded scene and not the
recipes' bytes; carrying them there would keep them resident. The recipe is passed out of
`load_generated_mesh` rather than found again, so the load makes one scan of the recipes a mesh, as
before R263. The staging's count of such recipes was not measured tonight.

**What the worker reads that it did not before R263.** A container's material records are read
while `reflect` is unknown as well as while `foliage` is, so a scene with nothing smooth reads them
for every container even once foliage is known: one more read a container (the case's count goes
from 2 to 3). And the worker's `known` now needs `reflect`, so a scene whose other facts are all
true no longer stops reading early unless something reflects. Both are small beside the 371 files
of the pair below, and both are in its figures.

**One rule, one source.** The factor-only case is the worker's own on the first load: a container's
material records and a glTF's materials, through the load's functions (`gfx::set_foliage_optics`
for the class, then `gfx::set_may_reflect` with the least a material with no map passes, 1, then
`gfx::material_reflects`). A map's least is never computed on the worker: the record is the load's
answer.

## The guess for a mesh nothing has recorded yet

| Guess | Wrong when | What it costs then |
|---|---|---|
| **false** (kept) | a scene whose only smooth surface is a map's, on the first load ever (and after its first such mesh's file changes) | one compile on the load's thread: the forest's 338 s cold, nothing warm, and the record makes it once |
| true | every scene with a map and no smooth surface: the staging, most imported content | the same compile, on every such scene's first load after new binaries, which is most scenes |
| start both | never wrong | a second driver compile beside the first on every scene the worker cannot decide: the cold resolve's 6 GiB of commit (W156, [the resolve's cold compile](resolve-cold-compile.md)) and a core for minutes, for a pipeline a scene with no smooth surface never draws |

A scene with no smooth surface must pay nothing: only false does that. It also reads no record (the
listing is empty, or names none of its files).

## The trade-off kept open: a least per source image

The per-mesh-file record is right after one wrong load, in either direction. It is lost when the
mesh file moves (the record is named by the path), and it does nothing for a second scene that
shares the texture but not the file. A least recorded **per source image** (its slot and its
identity) would be right in both directions at once and would follow a texture across scenes and
moved paths. The table above overstates the case against it: a pack's images are identified from
the pack's index with no read, and the worker already maps a recipe's strings to the pack's role
sets (`read_recipe`); what stays true is that an image named by path has no key until its bytes are
hashed (the load hashes every such image once a load, `ImageIdentities`), and a generated mesh's
maps are its generator's. For the forest's case — a map-smooth material in a scene file's mesh or a
placement's, a warm derived-data root — the per-file record works: the first load ever guesses false
and compiles twice, every later load is right until one of the inputs above changes, and then one
load is wrong. The per-image form is an open item of roadmap R263, not built.

## R240's left-over

The worker listed and read 3,531 mesh files on the forest's staging (175 ms against 107 ms warm,
6.9 s cold) because it opened every generator's file even with the foliage word known from the
scene file. A generator's file says only its foliage (by its generator) and, through a record, its
reflection, so once foliage is known and no record names the file it is not opened at all. Every
generator's file is now on the worker's list (a record may name a rock's or a ruin's), and only one
whose generator declares foliage is ever read for it.

## The staging pair

The forest staging (4,236 meshes, no material that may reflect), warm, the standing path, offscreen
at 3840 x 2160 with `--raster rt --shadows rt`, the bounce and micromaps, both binaries copied out
(base: main 512f229c; tip: this row's), the same `--ddc` and `--materials`, 2026-11-29 between
00:13 and 00:33 on a shared machine (other rows' flights and builds between the loads, the tip's
second load started at 100 % CPU and the base's at 3 %): every figure is an upper bound.

| Load | Listed / opened | Mesh reads (worker) | `renderer` stage | Load total | Early pipeline |
|---|---|---|---|---|---|
| base | 3,531 / 3,531 | 5.94 s | 5.20 s | 128.5 s | taken, 0 mismatched, 0.10 s |
| tip, first load | 4,235 / 371 | 6.13 s | 4.93 s | 132.3 s | taken, 0 mismatched, 0.21 s |
| tip | 4,235 / 371 | 5.60 s | 4.75 s | 155.7 s | taken, 0 mismatched, 0.10 s |

The early pipeline is still taken; the worker opens a ninth of the files it did (every generator's
file is listed now, and none is opened once foliage is known and no record names it); the stage's
wall time did not move with the count on this machine tonight, so what it holds is not the
generators' stats. Nothing was recorded (the staging reflects nothing), and no record was read.

**What the first flight found.** The tip's first build predicted `reflect` on the staging with no
record and its load found none (one compile more, "differs in reflect"): a water body's mesh, a
container whose factor is smooth, is the water class at the load. The worker is now told which
files are water (`MeshFileToRead::water`) and leaves what they say of reflection out, its factor and
any record that names it; the flights above are that build's. The worker's reads are a function of
their own (`read_declarations`), so `early_pipelines_tests.cpp` counts this off any device: a smooth
container and a recorded one as water bodies beside a rough glTF give `reflect` false, no record
read and none named, where the same files as surfaces give `reflect`.
