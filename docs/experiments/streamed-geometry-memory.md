# W202: what a streamed scene's geometry holds, counted (2026-12-23)

Roadmap W202, stage 1: the count, not the mend. **The fixture's figures are below (2026-12-27); the scene that raised the row has not been run with the count.** What each field of the summary's `geometry` block means is in `schemas/scene.schema` (`FlythroughGeometry`); what the renderer guarantees about it is in [renderer](../subsystems/renderer.md#what-a-streamed-scene-holds-counted).

## Why there is a count

A scene of thousands of authored meshes took 13,829 MiB with `--stream` and 7,715 without it, and 6,508 at a quarter page budget, of which 5.4 GB was in no block of the summary: the summary said what the textures and the ray tracing chain held and nothing about geometry. The `geometry` block is that figure, for a run with `--stream` and for one without, so the two can be set side by side:

| Kind | Fields | What it is |
|---|---|---|
| the layout | `streamed`, `meshes`, `pages`, `pinned_pages`, `slots`, `slot_bytes` | the page table, the pages no budget evicts, and the pool's slots |
| tables, device | `table_bytes` | the cluster, LOD and mesh records, resident either way |
| payload, device | `payload_bytes`, `payload_used_bytes`, `payload_whole_bytes` | the buffers of the five paged streams; what the pages holding a slot take of them; what every cluster's streams take uploaded whole |
| arenas, device | `arena_bytes` | what a world's tiles arrive into, inside the two kinds above but for its material entries and, where the mesh room compacts (R222), the scratch its moves copy through |
| paging, device | `page_table_bytes`, `staging_bytes` | the page table, the residency words and the request buffers; the staging ring and the feedback copies |
| host | `host_table_bytes`, `host_payload_bytes`, `host_source_bytes` | the records, which stay; the streams pages are copied from, which stay unless every mesh has a container; the page source's load buffers |

`payload_bytes` over `payload_whole_bytes` says whether streaming pays, and `payload_used_bytes` over `payload_bytes` how much of the pool is air.

**Beside the counters that were there.** `--memory-report`'s `place` block reads the same buffers, with a paged scene's pool inside `geometry` and `companions` and its two halves (used, and reserved) not told apart. Its `pages` is `page_table_bytes` and the staging ring; the feedback copies are the renderer's and only the `geometry` block has them. Its host figure has the vertex ids as well, which no page is copied from. The device case below holds the two to each other. Not counted by either: the allocator's own rounding, an imported mesh's extra vertex records, and the residency manager's host arrays.

## What the rule says

The pool is `slots * slot_bytes` (`plan_page_pool`, `page_pool.h`), and on many small meshes neither factor follows the budget:

- **a slot is the size of the scene's largest page.** Pages never span meshes, so a mesh of 32 triangles is a page of its own, under 1 KiB, in a slot sized for the fullest page of the largest mesh, near 128 KiB. One page over the target (a group that fits in no page) stretches every slot in the scene, and the vertex and triangle maxima may come from two different pages;
- **there are never fewer slots than meshes.** Every mesh pins a root page at least, and a pinned page has a slot whatever the budget says, so the pool is at least `meshes * slot_bytes`;
- **the budget buys small pages first.** The bound counts slots smallest page first, which on such a scene is nearly every page: a quarter of the bytes still gives nearly all the slots.

**One thing the pool holds is not in the rule**: where the load kept a sward's records ([G313](../subsystems/renderer.md#a-page-carries-its-vertices-shade)), they lie behind the pool's attributes, four bytes for every vertex a slot has room for. `payload_bytes` and `slot_bytes` are read off the buffers and have them; `payload_used_bytes`, `payload_whole_bytes` and the plan are the five streams alone, so over such a scene the used share reads a little low.

With the ray tracing chain each vertex of a slot takes twelve bytes more and each triangle three. The budget counts neither, and the pool holds them. So by the rule the pool is near its budget where meshes are large against a page, which is what streaming had been measured on, and many times the whole streams where they are not.

## The fixture

`page_pool_tests.cpp` makes 2,048 patches of 32 triangles, each a mesh of its own, beside one field of 32,768, at the default page target, in memory and with no device. Its slots, a slot's bytes and the streams uploaded whole are pinned in the test, whose message prints them with the quarter budget's. They are arithmetic over the page table, so no state of the machine is in them, and the test reaches each a second way:

- **the slots**: a patch is one cluster in a page of its own and the field is nine pages, so 2,048 + 9 = 2,057;
- **a slot**: the most vertices and the most triangles any page of the field has, 6,260 and 9,153, at 14 and 4 bytes each;
- **the whole streams**: 2,048 patches of 25 vertices and 32 triangles, 478 bytes each, and the field's pages, 45,456 vertices and 65,431 triangles with every level of detail: 978,944 + 898,108.

Where the builder cuts the field, the nine pages and what the fullest holds, is a build's result and not arithmetic; the test holds the count by itself.

| | rasterized | traced |
|---|---|---|
| a slot's payload | 124,252 B | 226,831 B |
| the pool with no budget, 2,057 slots | 255,586,364 B | 466,591,367 B |
| the pool at a quarter budget, 2,049 slots | 254,592,348 B | 464,776,719 B |
| the streams uploaded whole | 1,877,052 B | 3,429,825 B |

The 2,049 meshes make 2,057 pages, 2,049 of them pinned, so **the pool is 136 times what the scene uploads whole, and a quarter of the budget takes 0.4 % off it**. The field alone, the same nine pages, has a pool of 1,118,268 B over 898,108 whole. (This page said 8 pages, 951,584 over 888,708, until 2026-12-28: that was another field, of other heights, since the fixture seeded the field by the patches beside it.) The case holds the pool to more than eight times the whole streams and the quarter budget's pool to nine tenths of the full one, both of which follow from the arithmetic above. A smaller scene on a device, 256 patches and a field in 16 KiB pages, holds the summary's block, which reads the buffers, to the plan, which is arithmetic, streamed from host memory, from containers at a quarter budget, and traced.

## What is not measured

The scene that raised this has not been run with the count, so that its unnamed 5.4 GB is the pool is an inference from the rule and not a reading. That run is the next step; the mend is a stage of its own.
