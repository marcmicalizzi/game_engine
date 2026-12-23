# Where an instance's tint lives (R261, 2026-12-22)

**Status: built, its cases green on a card (2026-12-23).** Every figure below is arithmetic from the sizes of the types, but for the far tiles' clusters, which are counted; no cost in milliseconds is claimed. What a reader of the engine needs (what a tint is, its limits, who reads it) is [renderer](../subsystems/renderer.md#an-instances-tint); this page is why it is shaped that way.

**The question.** The scene placed a mesh with a transform alone, so one building whose stone is darker than its class's needed a material of its own, and a colour a building across a city would have been a material a building (the Toronto proof of concept's gap G-T67). Where does a colour an instance live, on the card and in the host's memory, so that a scene with none pays nothing and a scene of a million coloured instances pays little?

## What a tint is

A linear RGB factor, each channel in [0, 1], on the **base colour factor** of every material the instance draws. The tree's materials already carry such a factor, which the base colour's texture multiplies in linear light ([assets](../subsystems/assets.md)), so a tint is one more factor of a product, and a product has no order: before or after the texture is the same picture. What does matter is that it is applied before anything is **made from** the base colour: a metal's reflectance, a pane's transmitted colour, a projected material's three planes, and the stochastic sampler's means, which are kept as square roots and so scale by the tint's root. So it is applied to the material's row as the row is read, and never to the sampled result. (The glTF specification was not read again for this page; no number here rests on it.)

**[0, 1] and not above**, because the factor it multiplies is. A material meant to be tinted is authored at the lightest it is wanted. A wider range would spend the same eight bits on coarser steps.

## The free bits of the record

`gfx::InstanceDesc` is 96 bytes, pinned by a `static_assert`, and has no spare word: three rows (48), the cell (12), then nine words. `flags` has no spare bit. `terrain` is a level plus one, tested against zero by many readers.

`band` has them. Its bits 16 to 31 are the far end of [the hand-off by distance](../subsystems/renderer.md#the-hand-off-by-distance) and bits 0 to 9 its width. **Both mean something only under a hand-off role** (`flags`, bits 8 and 9), and `set_instance_handoff` stores zero in them where there is none. Bits 10 to 15 (the painted edge and the thinning code) mean something without a role too. So an instance with no role has 26 free bits, and three eight-bit codes take 24 of them: 0 to 7 and 16 to 31. Bits 8 and 9 stay spare.

**What that costs is the instance with a role**: a sward's patch, which is drawn as two forms that give way to each other, has distances where a tint would go. It takes none, and a scene that asks for one is refused by name. An instance whose hand-off byte holds only a density share is refused too: the two would fit, but nothing asks for it.

## The three places on the card

At one million instances, and 3840x2160 with traced primaries (8,294,400 shaded pixels):

| | `band`'s free bits (chosen) | A table beside the instances | A material row a colour, made at load |
|---|---|---|---|
| Card bytes an instance | 0 | 4, where a scene tints | 0 in the record; 128 (`ResolveMaterial`) times the mesh's materials, for each distinct (mesh, tint) |
| Card, a million instances | 0 | 4 MB | 0 where colours repeat; 128 MB where each is its own and a mesh has one material, 384 MB at three |
| Dependent reads added | 0: one more word of a record every reader already fetches by the same index | 1 a shaded pixel, 1 a reflection's or a bounce's hit | 0, but neighbours of different colours stop sharing a row |
| Work added where a scene tints | a test, a square, a product | the same, and the read | none |
| What it does not serve | an instance with a hand-off role; more than eight bits a channel; a factor over 1 | nothing | a streamed instance's row has to be made while the scene runs, and what is kept by material (the texture bound, the stochastic means, the reflection's record) copied a variant |

The free bits are the only place with no memory and no read added **when the feature is on**. The table is the fallback if the bits are wanted elsewhere: `instance_tint_code` changes, and an address goes into each reader's parameters. A row a colour is what a building that needs a different *material* wants, and a second entry in the scene's mesh list already does that.

**Scaling down.** Card memory is the same on every tier, which matters most where it is least: a row a colour is the only one of the three that could hurt an 8 GB card.

## The encoding

Each byte is the **complement of the factor's square root**: `f = ((255 - c) / 255)^2`.

- **The complement**, so a word of zero is a factor of exactly 1. An instance that declares no tint is then the record it was, byte for byte, with no flag to say so. A white tint is no tint, and the file's reader makes no entry for it.
- **The root**, because a linear byte steps by 1/255 of full scale, and beside a dark tint that step is a large part of the colour. Under the square the steps shrink with the factor. The stochastic means are packed the same way (`gfx::pack_stochastic_means`), so their product is taken on the roots.

## The list in the host's memory

`renderer::SceneInstance` is 144 bytes with two bytes of padding at its end, counted field by field, and three more inside its animation block, which other code overwrites whole. A 32-bit code does not fit. As a field it would have made every instance of every scene eight bytes longer: 8 MB a million, 80 MB at ten million, for each live copy, in scenes that have no tint at all. Launch memory is a budget, so **a tint is not in the struct**. It is an entry of a list beside the instances:

```cpp
struct InstanceTint { u32 instance; u32 tint; };   // sorted by instance, one entry an instance at most
```

- **What it costs**: two empty lists in a scene with none, and eight bytes a *tinted* instance. A scene that tints every one of a million instances holds the 8 MB the field would have cost, once.
- **The key.** In the load it is the instance's place in `SceneDesc::instances`, as it is for the scene's paint blocks, and the load walks the list beside the instances (no search). An instance handed to the world's tiles leaves that array, but not its place: a placement already carries it as `SceneInstance::motion_key`, in every ring and through every rebuild of a block, because a swaying tree's phase has to survive the same moves. So the entries of the streamed instances stay keyed by the place in the whole read (`SceneData::tail_tints`), and a tail instance's is found by its key when its block is written. That is a binary search, made only in a scene that has such a list, and never in a frame.
- **What is refused, and where.** The walk is right only for a list in the instances' order with one entry each, so `load_scene` checks that once. It also refuses an entry past the instances, one that names an instance with a hand-off, and any list in a scene whose instances are a grid the load lays out itself.
- **What it gives up.** A tint is the load's. Changing one while a scene runs would need the entry changed and the block written again; the tail's comparison of an instance with the one it holds (`GpuScene::InstanceKey`) does not see a tint, because the instance a tile hands back is the same instance with the same one.

**Two ways not taken.** A 16-bit index in the struct's last two bytes, into a table of colours: no bytes, but it spends the last padding of a type other work wants to add to, and it holds 65,535 colours. A code for every instance beside the array: four bytes each for all of them once one is tinted.

## What holds the readers together

One shader function, `tinted_material_of` (`material.slang`), stands in for `material_of` wherever a surface's colour is shaded, and it is `material_of` unless `gfx::k_spec_scene_tint` is given. The rule the cases hold is one sentence: **a tinted instance is the instance of a material whose factor is the product.** So each reader is compared with a material written with that product, by the same renderer from the same eye, and a reader that forgot the tint is wrong by the whole tint. No case needs a measured bound for that.

In [a far tile](../subsystems/renderer.md#the-far-forest) instances are merged and there is no record to carry a code, so the sentence is applied as it stands: a part is a (mesh, material, tint), and its material is the product. The tint enters a tile's cache key only where there is one, so no untinted tile is built again.

## Not measured

- The time of the test, the square and the product, and of the compile of the resolve's pipelines with the constant given. Pairs in one build: a scene's copy with a near-white tint on every instance against the scene, under traced primaries and shadows with the bounce at 4K, with watts beside the times.
- The clusters a far tile of a **city** gains from a colour a building. Counted on the renderer's own fixture (2026-12-23, `far_forest_tests.cpp`: 25 far tiles of 120 trees, about five a tile, every level): 214 clusters with no tint, 214 with one colour over every tree, 240 with a colour a tree. So the gain is the colours' and not the tint's, 12 % there, and a tile of many small parts, each less than a cluster, is where it would be more.
- `sizeof(SceneInstance)`: 144 is the count by hand; `content_class_load_tests.cpp` pins that it did not grow.
- Whether a card contracts the products so that a tinted instance and its product material differ by more than one code of the picture. An RTX 5090 does not: 0 codes apart in the cases (2026-12-23); no other card has run them.
