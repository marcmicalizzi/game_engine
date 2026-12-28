# What a document record costs in memory (roadmap D10)

[E38](e38-scheduled-npcs.md#memory-per-resident) found that a resident at LOD3 is its document record and that the record costs about 1.5 KB, 7.5 times what 05 §5.6 budgets. This page is the account of where those bytes are, owner by owner, what was taken out of them without changing a public call, a file or the journal, and what is left for the stages that change the representation. 2026-12-22.

## What was measured, on what, beside what

- **The document**: the bench's residents document (`doc.store.load.residents`, roadmap D40): 130,500 records in one layer partitioned into 64 tiles of 64 m — 99,846 residents with nine properties each (a position, four place ids as 32-character hex strings, two integers, two enum names) and 30,654 places with four (a position, an integer, a name, an enum name) — 79.5 MB on disk, loaded whole by `DocumentStore::load`. Every record is a root; the journal is empty.
- **The instrument**: `Document::footprint()` (`DocumentFootprint`, new with this row). It is arithmetic, not sampling: every container's block is its capacity times its element's size, summed by owner. It is held to the allocator two ways. The engine heap's owners must sum to what `mem::total_stats` counts: `footprint_tests.cpp` destroys a document and requires the bytes the heap got back to equal the footprint's engine lines exactly (a document built by commands with a journal and overrides, one loaded and saved, one loaded in part), and the bench row stops unless the heap's count is at or above the footprint's and less than 4,096 bytes above it (the manifest, which the document does not own, was 480 of them here). And beside it the row prints what glibc says the process's heap has in use (`mallinfo2`), which adds what the allocator spends on each block. The C++ heap's lines (`std::string` buffers and the store's one `new`) are arithmetic alone: no count holds them.
- **The row**: `doc.memory.residents` in `engine_doc_bench`; run alone on a kept document (`ENGINE_BENCH_DOC`), it prints a line an owner on stderr.
- **The machine**: a 4-core Linux container (Intel Xeon at 2.10 GHz), Ubuntu 24.04, GCC 13.3 `linux-gcc-release`, glibc 2.39. **Bytes and block counts are exact and do not depend on what else ran. Times do**: the machine was shared with other builds throughout (the bench's own state line read 100 % of the CPU used by other processes; load average 16 to 18 on four cores), so every time here is an upper bound and the load is compared by instructions executed (`valgrind --tool=callgrind`, the same command line for both binaries) and not by the clock.
- **Before and after**: before is the tree at D9's commit with the footprint added and nothing else changed; after is this row's commit. Same document on disk, same compiler, same flags.

**What the numbers do not cover.** The table is GCC's on Linux; [MSVC's release build](#msvc-2026-12-28) asks for one byte a record more. What a block costs on Windows was not measured: the engine heap there is `_aligned_malloc` (`core/memory`), whose cost is not the 17.6 bytes glibc's `aligned_alloc` cost here — a record is 8.06 blocks, so that figure matters and this page does not have it. Nor was a debug build, whose settings change `std::string`'s size (the module's size table leaves such types out for that). Only this document's shape was measured; where a figure depends on the shape (the property maps' spare capacity, below) the page says so. E38's 1,517 bytes was taken on its own generator's document (1,024 tiles), before D40 and D42 changed how a load reads, by a method its page does not state; the 1,046 this page starts from is not a re-measurement of it, and the two are not the same quantity.

## The bytes by owner

Bytes a record, over 130,500 records; "requested" is what the document asked its allocators for.

| Owner | Before | After | What it is |
|---|---:|---:|---|
| The layer's sorted map | 118.7 | **112.0** | 16-byte id and a 96-byte `ObjectRecord` (id again, a 32-byte type string, a 24-byte optional parent, a flag, a 16-byte map header). Before: 6.7 of spare capacity, the last step of a growth by halves |
| Property maps | 438.2 | 438.2 | one block a record: 56 bytes a property — a 32-byte `std::string` key and a 24-byte `JsonValue` — for 7.83 properties on average. **The keys alone are 250.4** |
| Property values | 208.4 | 208.4 | what the values hold outside themselves: the four hex ids 97.9, the position's array 72.0 and 24.0 of spare capacity (three elements in a block of four), the short strings 14.4. 6.06 blocks a record |
| Type names | 31.0 | 31.0 | a `std::string` past its inline 15 bytes: `engine.npc.Resident` 99,846 times and `engine.npc.Place` 30,654, both in 31-byte blocks |
| Composed index | 92.3 | **80.1** | 16-byte id and the entry (56, now 48), with 16.1 of buckets; before, 4.3 of spare capacity |
| Children | 17.0 | 17.0 | every record a root here: one sorted list of ids |
| Live list | 33.0 | **16.0** | the sorted list (16) and, before, the pending list a load filled with every id and kept after its merge (17.0) |
| Tile index | 18.8 | 18.8 | a sorted list of ids a tile (16, and 2.8 of growth's spare) |
| Change feed | 25.4 | **17.0** | one stamp a record at the load: revision and id (24), now the id alone (16) |
| What the store knows of the disk | 63.0 | **16.1** | the layer's index as filed (16) and, before, 2.9 of growth's spare in its lists and a hash map from every id to its place (28 and 16.1 of buckets) |
| **Requested, all owners** | **1,045.8** | **954.5** | |
| of it the engine heap, as its counter has it | 1,014.7 | 923.5 | in 7.06 blocks a record |
| of it the C++ heap (`std::string`, the store's one `new`) | 31.0 | 31.0 | in 1.00 block a record |
| **In use in the process's heap (glibc)** | **1,187.2** | **1,096.0** | 141.5 more: 17.6 a block over 8.06 blocks a record |
| The engine heap's peak during the load | 1,074.0 | 982.7 | `doc.store.load.residents`, run alone |

**Where the bytes are is the record's representation, and that has not moved.** 789.6 of the 954.5 bytes — the layer's map, the property maps, their values and the type names — are a record held as a generated `ObjectRecord` with a map from strings to JSON values: what the public calls hand out (`Layer::find`, `Layer::records`, `Document::visit_records`), what a command carries, and what the schema declares. Nothing inside `domain/doc` can make it smaller without changing one of those. What this row could reach is the other fifth, the document's own bookkeeping, which went from 249.5 to 165.0 a record (and from 204 to 144 before buckets and spare capacity, which is what the test pins).

### MSVC, 2026-12-28

`doc.memory.residents` in `msvc-release` on an i9-10980XE, after this row's change, the same 130,500 records. **955.5 bytes a record requested**: the engine heap's owners are the table's to the byte a record (923.5, in 7.06 blocks), the allocator's count 480 bytes above their sum as on Linux, and the type names are 32.0 where GCC's are 31.0, because MSVC's library rounds such a string's block to 32. A `std::string` is 32 bytes in both, so a property is 56 in both. A record of a tile not opened costs the same 76.4, a property set in the journal 1,337.0 bytes where it was 1,325, and the engine heap's peak during the load is 982.8 a record. The bytes are exact whatever else ran; the row's one time, the footprint's own pass at a median of 38.0 ms, is an upper bound (machine state: other processes at 49 to 50 % of the CPU). What the process's heap adds is not in the row there: `mallinfo2` is glibc's.

## What was taken out, and why each is safe

Every public call answers as it did, every file and the journal are the bytes they were, and the cases the module had pass, the randomized command tests and D9's tile-load cases among them. One of them has since been made to ask more: the bounded feed's, which now holds the exact ids after a trim.

1. **The place map is gone** (44.1 a record). `StoredLayer` kept, beside the layer's index as `index.json` holds it, a hash map from every id to the tile the index files it in, to answer one question a save asks about each id a commit named: where was this record filed? The index's lists are sorted, so the question is a binary search of the list for the tile the record stands in now — where it was filed unless the commit moved it, made it or removed it. Only those are searched for through every list, and a save with enough of them that a pass over the index is cheaper (`unknown × (tiles + 1) > records filed`) builds the map for itself and drops it with the plan. The debug build's check that the kept index equals one rebuilt from the layer still runs on every such save, and `footprint_tests.cpp` holds each of the three paths to the files a whole save of the same document writes.
2. **The pending lists give their block back** (17.0). The live list and the untiled list are each a sorted list and the ids whose membership changed since the last query, merged on the next one. A load touches every id, so the pending list held 130,500 ids, and after its merge it was cleared and kept. Past 1,024 ids of capacity it is now released; a smaller one keeps its block, so a command and a query in turn do not allocate each time.
3. **A feed entry is an id** (8.5). Every stamp is the revision before it plus one and appends one entry; a trim moves the floor to the last revision it dropped and a rebuild to the revision it stamps. So entry `i` changed at revision `floor + 1 + i`, no entry needs to say so, and `changed_since` skips `since − floor` entries where it searched for a revision. `validate_index` holds the feed's length to the revisions since its floor. The bound of twice the index is 32 bytes a record where it was 48.
4. **The index entry is 48 bytes, not 56** (8.0; with the id 64). The count of layers holding a record for the id was only ever compared with zero, which the layer mask says; without it the entry's fields pack into 48. Pinned in the size table.
5. **Blocks at their size where the count is known** (6.7 for the layer's map, 4.3 for the index, 2.9 for the kept index's lists). A partitioned layer's records were set one at a time into a map that grew by halves; the load now reserves the count it gathered. The composed index reserves room for the ids a layer or a tile's records bring that it does not hold yet. The kept index's lists are held at their size. A record read from a file keeps its property map at the size it has: nothing on this document, whose records have four and nine properties and the growth goes 4, 6, 9, 13 — and 56 bytes for each step short on a record of two, three, five, seven, eight or ten. What giving it back costs such a load was not measured: the map is moved to a block of its size, a move this document's records never make, so the instruction counts below say nothing of it.

**What a block at its exact size costs the first record made after the load** (arithmetic from the containers' growth, not a measurement). The layer's map and the composed index have no room left, so the first `CreateObject` moves both and leaves each half as large again: on this document 14.6 MB and 8.4 MB of entries moved in that one command, and about 56 and 32 bytes a record of spare capacity afterwards, which is nearly all this row took out. Before, the growth's last step left room for several thousand records first. A document that is read, or whose records are edited in place, never pays it. The figures above are those of a document as loaded.

**The load did not get slower.** Instructions executed by `engine_doc_bench '--filter=doc.store.load.residents*' --repeats=1 --warmup=0`: 14,334,524,527 before, 14,237,983,087 after, 0.67 % fewer (the reserves save more copying than the counting pass costs). By the clock the two cannot be told apart on this machine: the fastest iteration of three runs each was 1.12, 1.17 and 1.17 s before and 1.14, 1.18 and 1.31 s after, with other processes at 100 % of the CPU. The save rows (`doc.store.save.*`) were inside the same noise both ways; `save.residents`, one resident changed in a tile of about 2,000, read 10.0 and 11.9 ms before and 6.4 and 8.7 ms after, which is not evidence of a gain.

**One reduction was measured and left out.** Giving back the position array's fourth element as each record arrives saves 24.0 bytes a record (1,045.8 to 930.5 with everything else) and costs the load 1.9 % more instructions than before the row, 14,605,052,791: the only way to do it from outside the reader is to move the array. The row's rule is that a whole load is no slower, so it stays as read; the place to fix it is the reader, which could size an array as it closes it (first stage below).

## What is left, by stage

None of these is built. Each saving is arithmetic over this document's own counts unless it says otherwise.

| Stage | What changes | Saving a record |
|---|---|---:|
| 1. The reader sizes what it reads | `core/json`'s array and `core/schema`'s map reader close a container at its size; a `Vector`'s copy reserves instead of growing as it appends (a copied string or array holds up to half as much again, and reallocates on the way) | 24.0 here; a property map's steps on other shapes |
| 2. Values that fit in a value | an id (16 bytes) and a string of 15 bytes or fewer held in `JsonValue`'s 16-byte payload instead of a block: the four hex ids and the short strings | 112.4, and 5.06 of the 8.06 blocks (89 more in glibc's heap) |
| 3. Property names by field, not by string | a record's keys as its type's field indices (4 bytes) instead of 32-byte strings: the generated `ObjectRecord`'s map, so a change of the schema's generated type and of every reader of `properties` | 219.1 |
| 4. The record's header | the type as an index into the registry instead of a string and its block, the id held once | 59.0 and 16.0, and one block |
| 5. A record type with a population in typed columns | E38's proposal: a resident's fields at their schema sizes (four ids, a position, two integers, two enums: about 106 bytes), authored exceptions left in the document | about 680 of the 789.6, an estimate from field sizes, not a measurement |
| 6. The lists of ids as handles | children, live and tile lists as 4-byte slots of the index instead of 16-byte ids | about 38 of the 51.8 |
| 7. Tiles closed again | D9 opens a tile and nothing closes one: a record whose tile is not open costs **76.4** bytes (measured: the same document opened with no tile — 60.3 for the ids of the unopened tiles, a list and a hash map, and 16.0 for the kept index) against 954.5 held | 878.1 for every record of a closed tile |

Stages 2 to 4 together are 406.5 bytes of the 954.5 with the public record still a map of names to values in spirit, and all three change a type the schema generates or `core/json`'s value, which is why they are not this row's. Stage 7 needs no change of representation and is the one the runtime world's streaming would use; its floor, 76.4 a record, is D9's "index naming every record" and falls only with a change of the file format.

**The journal in memory is a separate cost, found on the way.** A committed patch holds its forward commands and their inverses, and the inverse of every command is the whole record as it was: one property set on each of 1,000 residents left 1,325 bytes a command in the journal (measured by the same footprint). A document that takes the runtime's write-back holds every such record again until the journal is truncated. Not changed here: what an inverse holds is the journal's content.

## Reproducing

```
ENGINE_BENCH_DOC=<a directory outside the repository> engine_doc_bench '--filter=doc.memory.residents*' --repeats=1 --warmup=0
ENGINE_BENCH_DOC=<the same> engine_doc_bench '--filter=doc.store.load.residents*'
```

The first run builds the document into the directory; the lines that start `footprint:` are the table.
