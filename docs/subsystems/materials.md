# materials (domain)

**Purpose.** The tiled PBR sets a generated mesh's parts sample, and the **material packs** that
hold their defaults. A tree's bark, a palm's fronds and a boulder's stone are not drawn from an
artist's textures painted onto a UV layout: the solvers ([flora](flora.md), [rocks](rocks.md)) lay
UVs in metres or in whole repeats, and a set — five images and the surface one repeat covers —
tiles over them. This module is the one place a set is described, checked, looked up by role in a
pack, and written into the `.clusters` container's materials, so the two solvers reach the renderer
by one code path rather than two copies of it (G60, the owner's decision of 2026-10-19).

**Why a pack, and why outside the tree.** The owner's material lab (StableMaterials and PBRify;
[content generation](../content-generation.md#material-packs)) makes sets permissive enough to ship
as every species' and rock type's default, overridable per recipe. The repository takes no binary
and no generated image (AGENTS.md), so the defaults travel as a zip with a manifest, fetched by
`tools/fetch-materials.ps1` into the git-ignored `content/materials/` with its licence beside it —
exactly as `tools/fetch-samples.ps1` brings the Khronos models into `content/samples/`. A checkout
without a pack draws what it always drew.

## A set

`materials::MaterialSet`: the paths of a base colour, a tangent-space normal map (OpenGL, +Y: green
points up the image, and since R202 every frame the engine reads it through, on a mesh, on the
ground and in a bake, agrees; [tangent-space convention](../experiments/tangent-space-convention.md)), a
roughness, a metallic and a height image, any empty for none, the set's `tile_m` (0.05 to 20 m) and
its `normal_scale` (glTF's `normalTexture.scale`, 0 to 4). A recipe's block is a set with paths
relative to the recipe (`engine.flora.MaterialSet`, `engine.rocks.RockMaterial`, the same fields); a
pack's role is a set whose images are named from the pack's root
([below](#a-packs-image-is-named-from-its-root)). `names_images` is the test of whether a recipe's
block replaces the pack's default: a block that only sets `tile_m` names no set.

**The override order**, `resolve_set`: the recipe's set when it names an image, else the pack's set
for the part's **role**, else none — the flat colour, and one log line naming the role, once per
role per process, so a scene of a hundred palms says it once.

**Roles** are `<species or rock>/<part>`, lower case: `palm/bark`, `palm/frond`, `palm/skirt`,
`broadleaf/bark`, `broadleaf/leaf`, `conifer/bark`, `conifer/needles`, `rock/granite`,
`rock/sandstone`, `rock/basalt`, `rock/limestone`. A new species follows the scheme
(`flora::flora_role`, `rocks::rock_role`).

## What the container records

`apply_set` writes a set into one material of a `geometry::ClusterFileData`:

- the base colour in the base-colour slot, the factor white (the image is the colour);
- **roughness alone in glTF's metallic-roughness slot**, the roughness factor 1 and the **metallic
  factor 0**. glTF reads roughness from G and metallic from B; a greyscale image decodes with
  G = B = the grey, and the zero factor makes the B read as no metal. Bark, leaves and stone are not
  metal, and packing a real metallic channel into B would need the solvers to decode and encode
  images, which they do not do (no io, and no image work at solve time);
- the normal map in the normal slot with the set's `normal_scale`;
- metallic and height **not in this generated-mesh adapter**: carried in the recipe and pack; native authored terrain separately packs height into B for substrate blending;
- for a part whose UVs are in metres (`UvLayout::metres`), a texture transform of scale
  `1 / tile_m` on every slot it fills (`geometry::encode_material_sampling`); a part in whole
  repeats already (`repeats`, a rock's charts) or a card that takes its image whole (`card`) gets
  none;
- **a card is a cutout**: a `card` set's base colour makes the material alpha-tested (glTF MASK) at
  the default cutoff 0.5, because a leaf card's image is the whole leaf and its alpha the leaf's
  outline; the content build then keeps that image's coverage down its mips and dilates its colour
  under the cut ([texture](texture.md#alpha-tested-masks)), and the renderer draws, casts and traces
  it through the mask ([renderer](renderer.md#alpha-tested-geometry)). An image with no alpha passes
  everywhere and draws what an opaque card drew;
- each image once in `image_paths`, shared by every part that samples it, with an empty `images`
  entry (named by path, no carried bytes): a recipe's own as the recipe spells it, relative to the
  recipe, a pack's as `pack:<path>`.

The solver then fills the **texture records** (`texture::fill_cluster_texture_records`, section
32): each image's roles and build options and a zero key, since an image named by path is not the
container's bytes — the host's texture step hashes the file. That is what lets
`engine-content flora --cache`, `engine-content rocks --cache`, `build`, `build-all` and the
renderer's scene reader build every image into `<ddc>/textures/<key>.tex` beside the container,
block-compressed and mipmapped like a glTF's ([texture](texture.md), [content_build](content_build.md));
without a derived-data root the renderer decodes the PNGs as it always could.

## A pack

A directory holding `pack.json` and the maps, one directory per role:

```json
{
  "format": "engine.materials.pack/1",
  "name": "palm-defaults",
  "version": "2026-10-19",
  "licence": "...",
  "roles": {
    "palm/bark": {
      "tile_m": 0.35, "normal_scale": 0.4, "normal_convention": "opengl",
      "maps": {
        "base_color": {"file": "palm/bark/base_color.png", "sha256": "...", "width": 2048, "height": 2048},
        "normal": {...}, "roughness": {...}, "metallic": {...}, "height": {...}
      },
      "provenance": {"models": [{"name": "StableMaterials", "revision": "..."}], "seed": 81231, ...},
      "licence": "StableMaterials: OpenRAIL-M ..."
    }
  }
}
```

`parse_pack` reads it whole or refuses it with the role named: a format word other than
`engine.materials.pack/1`, a role that is not `<word>/<word>`, a missing `tile_m` or map, a file
outside the pack (T191: by the rule a document holds a layer's file to — relative, no drive or
stream, no `..` component, no empty name, no control character, `\` a separator everywhere; it was
refused only when absolute, so `../../x.png` sampled any image the host could read, and a scene's
`load.materials` may name any pack directory; lexical, as that rule is, and no pack the tools write
names a `..`), a convention other than `opengl` (the renderer reads glTF's tangent space; a
DirectX map lit from below is the packer's to flip, not a guess here) or a number out of range. The
SHA-256s, resolutions, provenance and licences are for `tools/fetch-materials.ps1` and for people;
the engine reads the files and the numbers — and **takes the manifest's text as the pin of its files'
bytes**: `Pack::hash` is over that text, so a load that hashed a pack's file once keeps the answer in
the derived-data root under the pack's hash and never reads it again while the pack is the same
(roadmap W75; [content_build](content_build.md#one-hash-per-image-and-a-packs-from-its-manifest)). A
pack is changed by repacking it, which moves its hash; one edited in place without its manifest is
caught only where a missing texture is built from it. `pack_at(dir)` reads a directory's pack once per
process and keeps it (null for no `pack.json`, said once in the log); `repository_pack_dir(start)` is
`<repo>/content/materials` beside the `<repo>/ddc` that `geometry::find_ddc_root` finds, and
`default_pack_dir(start)` the same unless a test has switched the default off (below, "Where the
hosts find it").

**The generated sets stand behind it** (G148). `pack_at(dir)` also reads `dir/generated/pack.json`,
the pack `engine-content matgen` writes ([matgen](matgen.md#the-default)), and returns
`merge_packs(fetched, generated)`: every role of the fetched pack is the fetched pack's, every role
it lacks is the generated one's, the directory, name and version are the fetched pack's, and the
hash is over both, so a generated mesh's build key moves when either manifest does. Where `dir`
has no manifest of its own the generated pack is the pack. A role is therefore resolved in the
order recipe, fetched pack, generated set, flat colour. The log's "material pack" line says how
many of the roles are generated.

### A pack's image is named from its root

**The spelling** (G360, 2026-12-28). A pack's image is `pack:` and its path from the **material
root**, the folder `pack_at` was given, `/` between its names, as the manifest spells it:
`pack:palm/bark/base_color.png` for a role of the root's own `pack.json`,
`pack:generated/sand/dune/normal.png` for one of the generated sets'. The generated folder is part of
the name because both manifests may say `rock/granite/normal.png` and mean two files, and a reader
that tried one and then the other would be guessing. That string is what a role's `MaterialSet` holds,
what `apply_set` writes into the container, and what the pack's image index keeps
([content_build](content_build.md#one-hash-per-image-and-a-packs-from-its-manifest)). It is a
function of the manifest alone, so a built mesh holds no place of the machine that built it.

**The file it is** is `materials::image_file(recorded, source_dir, pack_root)`, the one rule every
reader of a pack's image goes through (the content build's texture step and generator hosts, `engine-content info`,
engine-host's `content.images` check, and the renderer through `renderer::source_image_file`): a
`pack:` name under the material root **this** host reads (`Pack::root`), anything else as before,
beside the source mesh or itself when absolute. The root is the one the default lookup or
`--materials` gave, in which the fetched pack's roles already stand before the generated ones. With no
pack to look in, or for a name that would leave the root (the manifest's own rule, applied again
because a container is bytes from anywhere), the recorded string comes back unresolved: a file that is
not there, which every reader already answers for. **Two readers are given a container alone** and
look in the repository's pack and no other, so one built with `--materials` of another folder's, or
read by a program with no repository above it, has images they cannot find. They say so rather than
leave them out: `engine-content info` counts them in its `cost` (`unresolved_pack_images`, and each
such image's row says `unresolved` with the name in place of its size), and engine-host's
`content.images` in its message and its `value`. A pack's image that is there but cannot be decoded is
not counted: its row in `info` has no size and does not say why.

**`pack:` is reserved.** No plain path is taken for one by accident: Windows allows no `:` in a file's
name, and a URI allows none in the first segment of a relative reference. A glTF that spells an image
so all the same has it recorded as `./pack:…`, the same file and no pack's. A recipe whose own block
says `pack:rock/granite/normal.png` names the pack's file.

**A deposits or a ledges layer names its images so and no other way** (G364). Those two placement
generators write their recipes for a place under the derived-data root, where a path beside the scene
means nothing, so until G364 they made every image absolute against the scene's folder first. The
recipe is what the mesh is keyed by, so the key, and the image name in the container, held that folder:
the same scene in two places built every such mesh twice, and a `pack:` name was joined onto the folder
too and found no file. The name now goes into the recipe as the layer spells it, and one layer read
from two roots is one recipe and one key. Any other path is **refused by name when the scene opens**,
in one sentence that says the entry and its layer, the path as it was given, the form that is taken and
the mend (`…: ledges layer "scarp": material.normal is "own/n.png", and an image here is taken only as
pack:<its path from the material root>: put the file under a material root and name it by its pack`):
relative to nothing, two scenes that each hold a `normal.png` would share one key and the second would
draw the first's, and absolute it is the machine's folder again. So is a `pack:` name that would leave
the root (`materials::stays_in_pack`, the manifest's own rule): it would enter the key and find no file.
An image of a scene's own goes under a material root; no tracked scene names one. A far tile's
recipe lists such meshes by their path from the derived-data root, so its key names no folder either
([scene_gen](scene_gen.md#a-far-tile), G365).

**Until 2026-12-28 both held the folder.** `parse_pack` joined it onto every map's file and
`apply_set` wrote the result, so a container's bytes really did depend on where the pack stood, and
the hash took the folder in to say so. The price: a large scene whose material folder was renamed
built 604 of its 674 meshes again to draw the same pictures. Dropping the folder from the hash alone
would have been worse than leaving it, since a moved pack would then have found containers naming
files that were gone, so the two changed together.

**A container built before that** needs nothing done to it by hand. One in the derived-data root is
under a key nothing asks for any more, so the mesh is built once under its new key and the old entry
is left for whoever clears the root. One written to a named output records the old build key, so
`build-all`, `engine-content flora` and the rest find it out of date and build it again. One that is
handed to a reader outright as a `.clusters` is not rebuilt by anybody: its absolute paths are plain
paths and are read as such, which is right for as long as the pack is still there. There is no second
reading of the old spelling. No level of detail, no material and no texture differs, so the pictures
do not change; the textures, keyed by their images' bytes, are not built again.

**How a role's texels are placed** (R131). A role may say `"sampling": "stochastic"` (or
`"tiled"`, the default, which every pack before the key reads as); anything else refuses the pack.
A stochastic set is drawn at three tiles of a triangle lattice in the material's UV plane, each at
its own offset, blended so the set's mean and contrast hold — no visible repeat over a cliff many
times the set's size ([renderer](renderer.md#stochastic-mesh-materials)). `MaterialSet::stochastic`
carries it, and `apply_set` writes it as `geometry::k_material_sampling_stochastic` in the material's
sampling record's `flags` word (what was its `pad`, zero in every older container), so a tiled set's
container is the bytes it always was. A rock recipe's `material.sampling` (`Tiled` or `Stochastic`,
rocks schema `RockMaterial` version 5) overrides the chosen set's — the recipe's own images, which
are tiled unless it says so, or the pack role's — for boulders, outcrops, scree, cliffs and
deposits alike, and an absent one leaves the recipe's key what it was. `tools/pack-materials.ps1`
writes `sampling` from a role's `material.json` when it names one, and **otherwise `stochastic` for
every `rock/*` role** and `tiled` for the rest: a rock set is laid over cliffs many times its repeat.
The pack in `content/materials/` today predates the key and stays tiled until it is repacked.

**Foliage optics** (R164; [renderer](renderer.md#foliage-lit-from-both-sides)). A role may say what
its two-sided surface does with light from its far side: `transmission`, the diffuse transmittance
as a share of the reflectance, and `normal_spread`, the share of its normals that are a sphere's
(a card of needles), each 0 to 1 and 0 when absent. `apply_set` writes them into the alpha word of
a double-sided material, **replacing the part's own only where nonzero** (flora's leaves and
needles declare theirs: [flora](flora.md#foliage-optics)); a set that names neither leaves the
container's bytes as they were. A card set's alpha-test re-encode keeps the part's optics.

**A pack is in the build key, not the source hash.** `assets::generated_mesh_build_key` combines
`pack_key` — a hash over the bytes of `pack.json`, and over those of the generated sets' manifest
where there is one — into the generated mesh's cache key when the pack has roles, so a palm built
with a pack's defaults and one built flat are two entries, a changed pack is a new key, a **moved pack
is the same key** (G360: neither the hash nor the container holds the folder), and a build
with no pack keys exactly as before packs existed. The source hash stays the recipe's alone, so a
scene that names a mesh by its hash still finds it. A changed pack rebuilds every generated mesh,
which costs a second each; keying per role would save that and is not worth its complexity yet.

**The one exception is a recipe that bakes a pack's images** into its far cards (a conifer and the
other species with an impostor chain, the wetland's plants): their bytes are in its source hash, so
the hash is taken with the pack the mesh is then built with. `engine-content flora` and the
renderer's load always did; `build`, `build-all` and engine-host's `content.build` do since G363
(2026-12-29), and until then refused every such recipe wherever its role was in the pack, because
the generator found another hash than the one they had taken with none
([content_build](content_build.md)). Those three read the recipe's few pack images on every run, a
run that finds the mesh up to date included.

### What the key does not notice

The key covers the manifests' text and **never an image's bytes**, because reading them would cost
every start the whole pack to learn that nothing changed. So an image edited in place under an
unchanged manifest leaves every key where it was: the meshes are not built again, and need not be,
since a container holds the image's name and not its texels (a far card's baked ones apart). The built texture, though, is found by
the hash the pack's index took first, and so is a far card whose generator baked the image and put
that hash in its source hash: a load shows both as they were until something reads the file.

Two folders that hold the same manifest and different images are one pack to the key too (since
G360; until then the folder told them apart): under one derived-data root the second is answered by
the hashes the first was read with, and draws the first's textures. A copy repainted for a
comparison needs a manifest of its own (a changed `version` is enough) or a derived-data root of its
own.

Whether the manifest itself moves when an image does depends on who wrote it:

- **a fetched pack's does.** `tools/pack-materials.ps1` writes each map's SHA-256, width and height,
  and `tools/fetch-materials.ps1` checks every file against them, so a pack whose image changed is a
  pack with another manifest and another key;
- **a generated one's does when `engine-content matgen` next runs** (G362, 2026-12-29). The manifest
  names what an image was made from, the recipe's key and the generator's version under `provenance`
  ([matgen](matgen.md#the-command)), and since G362 what it is: each map's SHA-256 beside its file,
  width and height, over the bytes just encoded for a set the run builds and over the file as it
  stands for every other set of the pack. A generator changed without its version is therefore
  another key wherever it builds the set, where it used to keep the old one.

**A generated image painted over by hand is seen only after matgen has run over the folder.** No host
reads an image to make a key and nothing but matgen writes that manifest, so until it runs the key
is the old image's, and so are the image index and the built textures it finds. The run hashes the
painted file and leaves it there: a set whose key still matches is not built again, and `--force` is
what puts the generator's image back.

**What the manifest's version does, and an older manifest.** The generated manifest's `version` is the
generator's (`matgen-` and `k_matgen_version`), a label in the text the hash is over; nothing compares
it, and it did not move for the hashes, since no image's bytes did. Nor did the format word, which
fetched packs share and whose maps have a `sha256` already. A manifest written before the hashes is
replaced whole by the next matgen run, no set being built again for it, and there is no reading of
the older shape to keep: no host reads a `sha256`, and matgen does not look whether one was there.
**A manifest written before G362 carries no map's hash, and every host still reads it under the key it
always had, so it protects no better than it did until `engine-content matgen` has run once.** The new
text moves, once, the key of every mesh and far tile built with the generated sets, and the pack's
image index.

**Where the hosts find it.** `engine-content flora` and `rocks` take `--materials <dir>` and
`--no-materials`, and default to the repository's; `build` and `build-all` use the repository's for
a generated mesh; the renderer's `SceneDesc::materials` names one, and is otherwise filled with the
repository's **whatever the derived-data root** — named, looked up, kept or switched off with
`cache = false` (T103, 2026-11-11). Until then the lookup sat inside the branch that looked the
cache root up, on the reasoning that the repository's defaults go with the repository's cache; but
the pack is the checkout's and the cache is the caller's, and every picture of two days was taken
with `--ddc` and drew its rock, scree, walls and stones as smooth constants without anyone asking
for that (the escarpment check scene: 5 textures with `--ddc` alone, 11 with `--materials` named).
The load's report says which pack it resolved (`SceneLoadReport::materials`, engine-view's summary
`load.materials`, `render.load`'s `RenderSceneInfo.materials`; empty for none), so nobody infers it
from a texture count again.

**Every default lookup is one function, and a test switches it off.** `default_pack_dir(start)` is
what the renderer's load, `engine-content flora`, `rocks`, `cover`, `build` and `build-all`
(`content_build::repository_pack`) and engine-host's `content.build` call when no pack is named; it
is `repository_pack_dir(start)` — `<repo>/content/materials` — unless the process variable
`ENGINE_DEFAULT_MATERIALS` is `0` (`k_default_materials_env`), when it is empty. **The test main and
the bench main set it to `0`** before anything else (`tests/support/test_main.cpp`, `bench_main.cpp`),
so every in-process load and every `engine-view`, `engine-host` or `engine-content` a test starts
inherits it and reads no machine's pack. That is the test-hygiene rule (`AGENTS.md`, "Test hygiene"):
a test owns nothing outside its own scratch directory, and the checkout's `content/materials` is
state a test does not own, which one worktree has fetched, another generated and a third lacks, so
a test that read it would pass on one and fail on another for the same tree. The alternative, every test naming an empty pack, was about
250 call sites in 100 files, and the next test written forgets. It is set, not defaulted, so a
developer's shell does not decide what a test reads. A named pack is always honoured, so a test that
wants one names it; the one test that wants the *lookup* (engine-cli's content-build parity test,
which builds a repository of its own with a pack in it) holds
`test::ScopedEnv(test::k_default_materials_env, "1")` for its case. The two CTest scripts that start
a host loading a scene without a test main above it set the variable in their own lines:
`tools/mcp-check.ps1` (`mcp_bridge.mcp_check`, `mcp_check_connect`) and
`tools/export-game-sdk.Tests.ps1` (`tools.game_sdk`). The tools that measure name theirs:
`tools/frame-budget.ps1` flies with none, so a budget is a function of the tree
([bench](bench.md#frame-budgets)); `tools/flythrough.ps1` names none and passes no `--ddc`, so it
drew with the checkout's pack before T103 and does now, and its summaries' `load.materials` say
which; a packaged game (`tools/package-game.ps1`) names its shipped pack with `--materials` when it
ships one, and otherwise has no repository above it to find one in, so it draws with none either
way. What *writes* the default pack
is not blinded: `engine-content matgen` with no `--out` writes under `repository_pack_dir`.

## The first pack (2026-10-19)

Made and fetched locally, nothing committed: the material lab's three palm picks — Bark A as
`palm/bark` (2K, `tile_m` 0.35, normal strength 0.4; StableMaterials then PBRify's upscale), Green
C as `palm/frond` (1K, 0.12, 0.25; StableMaterials, PBRify rejected by the lab for its mottling)
and Dry B as `palm/skirt` (1K, 0.12, 0.25; StableMaterials and PBRify) — and the lab's generic set A
as `rock/sandstone` (2K, 0.5; StableMaterials, a "warm beige limestone" prompt, ungraded) for the
rock half of the proof. The staging script copied the files the lab's `materials.json` names and
checked every one against the lab's own SHA-256 before packing; `pack-materials.ps1` made
`materials-palm-2026-10-19.zip` (22.7 MB, 20 maps) under `game_engine_local\packages\`
and `fetch-materials.ps1` unpacked it into `content/materials/` against its hash.

`engine-content flora content/flora/date-palm.flora.json --ddc <scratch>` found the pack beside the
repository, built the palm with nine images and their textures in **4.9 s** cold (msvc-debug, the
texture step's nine BC7/BC5 builds 19.2 s of job time spread over the pool; CPU 43% busy with other
work when it started) and in **0.76 s** with the textures already built; the sandstone boulder with
three images in **4.4 s** cold. The `.tex` files: the bark's three 2K maps 5.59 MB each (BC7 colour,
BC7 roughness, BC5 normal, twelve levels; PSNR 53.7, 57.1, 56.1 dB against their sources), each
frond and skirt map 1.40 MB at 1K (eleven levels), **25.2 MB for the palm's nine** from 9.5 MB of
PNG, and 16.8 MB for the boulder's three.

**What the captures showed** (offscreen through engine-host from the built container and the
scratch cache, 800 × 600, shadows off, under the GPU lock; captures in the scratch directory, not
committed). The trunk reads grey-brown with the bark's fine vertical fibre and its **repeated dark
marks every 0.35 m up the trunk** — the lab's own note on Bark A ("repeated marks remain visible")
holds on the mesh, as a regular slash pattern a few rings apart; from 3 m the mip chain softens the
fibre where the decode of level 0 alone (the same container with no cache) shows it sharp and
shimmering, which is the texture step doing its job. The collar's boots carry the bark too. The
green fronds read dark olive and the skirt muted tan, the colours the lab graded them to; at every
distance captured the leaflets are a few pixels wide, so the fronds' grain along the rachis is not
resolvable — the rachis takes the set's colour evenly, and whether the grain runs the right way
waits for a capture close enough to see it. The flat palm and the textured one have the same
silhouette and nearly the same overall colour from 15 m. The **sandstone boulder** shows the set's
normal map well (cracks and pits over the bedding bands) but its base colour is a **saturated
yellow**: set A is the lab's raw, ungraded output, unlike the palm picks, and is a stand-in for the
pipe, not a sandstone.

## A wet surface

**Written and not yet built or run** (2026-12-23, roadmap W408): none of it has been compiled, and nothing is measured.

A scene may say how wet the rain has left it and which of its materials take water. `Sky.surface_wetness` is one number for the whole scene, [0, 1], the share of a surface's pores that hold water; it is constant while the scene runs. `Mesh.wetting` says what a mesh's materials are made of, by a **kind** (`Brick`, `Sandstone`, `Limestone`, `Travertine`, `Granite`, `Softwood`, `Hardwood`, `Cotton`, `Sealed`) or by an open porosity of the author's own, a later entry over an earlier one. The kinds' numbers are `wet_kind_porosity`'s (`systems/renderer/wet_surfaces.h`), each with its source in [the grounding](../experiments/wet-surfaces-grounding.md). **A material nobody described is drawn the same wet or dry**: no mesh is guessed from its name.

**One model.** The darkening and the gloss are the wet ground's functions ([terrain](terrain.md#wet-ground), `wet_ground.slang`), unchanged; `wet_surface.slang`'s `wet_surface_term` says which of them a surface takes:

| Surface | Colour | Roughness |
|---|---|---|
| Porous | the ground's factor, by saturation times porosity over 0.3, whole where water stands (past 0.85) | the ground's damp 0.7, by the same share of grains, then the film's 0.05 |
| Sealed (porosity 0) | its own | its own, then the film's 0.05 |
| Metal | its own | its own |

The ground weighs the damp smoothing by the saturation alone. A wall weighs it by its pores too, so a tight stone is barely smoothed and the rule runs into a sealed surface's without a step; from a porosity of 0.3 the two are the same numbers.

**What is measured here and what is a choice.** Measured: that the ground's factor meets the mean of 23 wetted bricks and, less closely, four concrete pavers, and the porosity of each kind. Chosen, because no source read gives a figure: the same factor on sandstone, limestone, travertine, granite, wood and cotton, and the gloss of every wet surface, which is the ground's 0.7 and 0.05 taken as they stand. Chosen too are the two thresholds: the porosity of 0.3 from which pores weigh whole, which is the low end of a sand's, and the 0.85 of the pores full past which a film stands. Both are the ground's, and no source read gives either for a wall. A scene that states a wetness takes those choices; none is on by default.

**Who reads it.** The resolve, the bounce's hits, a reflection's hits, what is seen through water, and the reference path tracer, each last of what the material gives and before the lighting. Through water, and from [an eye under it](water.md#an-eye-under-the-water), the surface keeps its darkening and loses its film (`wet_surface_under_water`): the water's own surface is the top, and is counted once. A film takes a wall under the roughness at which the resolve traces a mirror ray ([renderer](renderer.md), "Which pixels trace"; [the glossy band's end](renderer.md#glossy-reflections-between-a-mirror-and-a-matte) in a load that draws one), so the upload marks those materials as ones that may reflect.

**What a dry scene pays: nothing.** The read is behind `gfx::k_spec_scene_wet` (408), given to a pipeline only where the scene has both a wetness and a material that takes it (`wet_surfaces_held`). Then the material table opens with a record (`gfx::WetSurfaceRecord`), and carries behind its materials a word a row and an entry a band; no word of any frame block is taken. A wet scene pays one read of the table for every surface pixel and hit, and the term where the row has a word.

### Above a waterline

A body of still water may state `wall_wet_m`: how high a wall that stands in it is wet. The band is whole at the level and falls to dry at that height by the ground's fringe curve, on the materials `Mesh.wetting` names, and the larger of it and the rain's wetness is drawn. **There is no default**: like walls measured differ by as much as the height itself. The shape of the fade is a choice, since no source read gives a wall's; so is the most a body may state, 10 m, a guard against a wrong unit and not a height any wall was measured at. The band reaches everything in the box round the body's outline, in x and z, so a wall behind the shore and lower than the band's top is wet too. A body with a tide or a live state is refused one, since its level moves and the band is laid once.

### What it does not do

- **Nothing dries.** No source read says how long a wall looks wet after a shower, so the wetness is a constant.
- **Nothing shelters.** `wet_surface_shelter` answers 1 everywhere; it is the one place a map of what stands overhead is to be asked.
- **A mesh a streamed tile hands over, and a far forest's merged tile, stay dry**: their materials come after the words are laid.
- **Under water a surface is as wet as the scene says**, not whole: with no rain and no band, a pier's drowned part draws dry. Where its body states a band, what is under the level is whole.
- Water does not gather in hollows or run down a face, and no drop stands on a metal or a wax.
- A film's top is the material's one specular lobe at F0 0.04, not water's 0.02, and the surface's normals are not smoothed under it. Its way in is the diffuse mean and not each light's angle. A metal is drawn dry.
- A pane's own tint, foliage, water and a layered ground take no word.

## Not yet

- **The sets themselves**: the oak's, the spruce's, the leaf and needle cards' and the four rocks'
  ([content/materials/README.md](../../content/materials/README.md) says what each needs), and a
  hosted default pack whose hash `fetch-materials.ps1` pins.
- **Roughness alone costs a BC7 texture.** The metallic-roughness slot is built BC7 linear
  ([texture](texture.md), "Formats per slot") because a glTF packs two or three channels there; a
  greyscale roughness needs one, and BC4 would halve it (the palm's three roughness maps are 8.4 MB
  of its 25.2). A slot record that says "one channel" — or packing roughness and metallic at build
  time — is the fix; it changes texture keys, so it is texture's to decide.
- **Height and metallic in generated meshes** remain carried but unused by `apply_set`.
  Native authored terrain already reads height for layer blending, not displacement.
  R97 changes normal/roughness filtering: built normal maps carry a separate BC4
  variance chain, independent of height and metallic, and unresolved slopes widen GGX
  roughness instead of flattening a distant normal without compensation
  ([texture](texture.md#normal-variance-r97)). A metal part still needs its metallic
  channel packed into B.
- **A host's pack over the protocol**: engine-host finds the repository's pack whatever `ddc` a
  client names (T103), and `RenderSceneInfo.materials` says which it used; but `render.load` has no
  `materials` field yet, so a client cannot name another one.
- **A set that asks for a projection by its surface's facing** (R236): an imported mesh's material asks through its glTF `extras.projection` or the scene's `Mesh.projection` ([renderer](renderer.md#a-material-mapped-by-its-surfaces-facing)), but a set has no `projection` key beside its `sampling` one yet, so a generated mesh's role cannot ask; a building kit's walls would be the first to want it.
- **A set that carries a detail map** (R468): a scene lays one on any mesh's material ([renderer](renderer.md#a-detail-map)), but a set names none beside its maps, so a role cannot bring its own.
- **Per-role keys**: the pack's key is over the whole manifest, so changing one role rebuilds every
  generated mesh (a second each, and the textures are keyed by their bytes, so none of them
  rebuild).

## Invariants

- A set with no image changes nothing; a set's images are shared, never repeated, in
  `image_paths`; the transform is `1 / tile_m` on metres and the identity otherwise.
- The recipe's set wins over the pack's, the pack's over none, per part.
- A pack is read whole or refused; the same text in another directory is the same key and the same
  recorded names, and a text that differs by a byte is another key.
- No string a pack contributes to a container, a key or a derived-data index names a place on a
  machine.
- `pack_at` reads a directory once per process.
- A generated set never replaces a fetched pack's role; it fills the roles the fetched pack lacks.

**Public API.** `include/domain/materials/materials.h`: `MaterialSet`, `names_images`,
`set_in_range`, `UvLayout`, `apply_set`, `k_pack_image_prefix`, `is_pack_image`, `image_file`,
`PackRole`, `Pack`, `parse_pack`, `merge_packs`, `pack_at`, `root_of`,
`repository_pack_dir`, `default_pack_dir`, `k_default_materials_env`, `find_role`, `pack_key`, `resolve_set`, `k_pack_format`, `k_generated_pack_dir`,
`k_tile_min_m`, `k_tile_max_m`, `k_normal_scale_max`.

**Depends on.** `base`, `containers`, `hash`, `json`, `log`, `io` (`pack_at` alone), `geometry`
(the container's material records). Not a capability: `assets`' generator inputs carry a pack, and
a module that is not a capability may not depend on one (ADR-0027), so this sits below `assets`;
the flora and rocks capabilities link it.

**Testing.** `tools/dev.ps1 test -Filter materials`: a set into a container's slots (roughness
alone, metallic zero, the transform on metres, none on a card, a card alpha-tested at 0.5, shared images, an empty set a
no-op); the override order; a pack read and refused for a bad role, format, convention, missing
map and `tile_m` out of range, its key moving with a byte of its text and not with its directory;
the file a recorded name is, under either of two roots, and a climbing one left unresolved; `pack_at`
once per directory and none where there is none. **A moved pack end to end** is
`apps/engine_content/tests/pack_place_tests.cpp`: two repositories of the test's own with one pack at
two places, `build-all` by the second skipping what the first built and writing the same bytes, no
file naming either; and a small conifer that bakes that pack's needles, built by `build-all`, up to
date the second time and given the same identity by `build` (G363). **A generated image changed** is
`matgen_tests.cpp`'s beside it ([matgen](matgen.md)). The solvers' own tests hold them to it
([flora](flora.md), [rocks](rocks.md)),
`cooked_load_tests.cpp` moves a pack between two loads of one derived-data root,
`flora_scene_tests.cpp` takes a palm with a pack through the renderer's cache into built textures,
and `tools/materials-pack.Tests.ps1` (`tools.materials_pack`) runs the two scripts.

**Performance notes.** Nothing here is in a frame: a set is applied once per container build, and
a pack is read once per process.
