# The migration corpus

Old documents and saves that every schema migration must still load ([plan 03 §3.8](../../docs/plan/03-data-model.md#38-schema-evolution): "every migration is tested against it in CI; deleting a migration is forbidden while any corpus entry needs it"). Committed as fixtures, like `content/input-logs/`: each is a file set this directory describes, and a test loads every one on every build and holds it to what this page says it must produce.

`.gitattributes` here turns off every line-ending conversion: a save's manifest hashes every byte of its files, so a checkout that turned `\n` into `\r\n` would make every save refuse to load, naming the first file it changed.

## `saves/` — save games, and the documents they hold

A save is a directory the world capability writes and reads ([world](../../docs/subsystems/world.md#save-and-load), [ADR-0042](../../docs/adr/0042-a-save-is-the-store-the-document-and-the-drivers.md)): `save.json`, the manifest, naming every other file with its size and hash and every format with the version it was written at; `document/`, the session's document directory; `world.db`, the persistent store, a SQLite backup — the one binary file, 40 KB, five 8 KiB pages; and the player's `input.jsonl` and `input-map.json`. **One save per version of the format that has existed**, starting with the one the format began at. A save is never rewritten once committed — it is what a version wrote, and the point is that a newer build still reads it.

**The test** is `apps/engine_cli/tests/save_tests.cpp`, "save corpus: every save loads, migrates, and runs on as it was measured to". For every directory here, in a fresh engine-host, it runs `session.load_game` into its own scratch directory and checks the tick, the state hash the manifest recorded, the state hash of the loaded world, and every migration step; then runs one more game second with no new input — the player keeps the log its save kept, so a key held at the save stays held — and checks the state hash after it. The table in the test and the table below are the same numbers, and the test also fails when a directory here is not in its table or a row has no directory. The hashes are `world::state_hash` ([world](../../docs/subsystems/world.md#the-persistent-state-hash)) and are the same on MSVC, Clang and GCC. A build without the kinematics capability (the `*-no-ecs` presets) cannot move the carts these worlds hold, so it refuses every save naming `engine.kinematics.Mover`, which the test checks instead.

### What each save is

Every save so far holds the same world, the one the replay test runs ([world](../../docs/subsystems/world.md#save-and-load)): a document with one partitioned layer, `places`, on a 32 m grid — 48 `engine.world.Node` places on a strip of tiles from x = −2 to 13 and z = −1 to 1, and six `engine.kinematics.Mover` carts set to drive across the tiles' edges, one of them a place's child — streamed under rings of 1.5 and 3 tiles with the inner ring simulated, round two observers: one walking +x at 20 m/s, and the player, steered by a WASD log through a `move` action at 10 m/s, that has pressed W at tick 30 and D at tick 90, released W at 160, and still holds D. Each was taken after tick 300 (game time 5,000,100 µs), with 43 tiles active.

| Save | Written by | Formats it names | Loaded tick | Hash in its manifest | Hash once loaded | Migrations | Hash after one more second |
|---|---|---|---|---|---|---|---|
| `v1` | the first save format, 2026-09-25 (no `saved_by`) | `engine.world.SaveManifest` 1, `store.tables` 1, `engine.input.log` 1, `engine.world.TileProjection` 1, `engine.world.WriteBack` 1, the document's `DocumentManifest`, `LayerFile`, `Patch` 1, `engine.world.Node` 1, `engine.kinematics.Mover` 1 | 300 | `8a6d7d078e00bcbf` | `3d528309eea2b9df` | `engine.doc.LayerFile 1 -> 2`, `engine.doc.Patch 1 -> 2`, `engine.kinematics.Mover 1 -> 2`, `engine.world.Node 1 -> 2`, `engine.world.SaveManifest 1 -> 2`, `engine.world.SaveObserver 1 -> 2`, `engine.world.TileProjection 1 -> 2`, `store.tables 1 -> 2` | `62b5d7d8f5126517` |
| `v2` | `engine-host 0.0.1`, 2026-09-25 | as `v1`, with `engine.world.SaveManifest` 2 (it added `saved_by`) and `store.tables` 2 (it added `events.payload_version`) | 300 | `3d528309eea2b9df` | `3d528309eea2b9df` | `engine.doc.LayerFile 1 -> 2`, `engine.doc.Patch 1 -> 2`, `engine.kinematics.Mover 1 -> 2`, `engine.world.Node 1 -> 2`, `engine.world.SaveObserver 1 -> 2`, `engine.world.TileProjection 1 -> 2` | `62b5d7d8f5126517` |
| `v3` | `engine-host 0.0.1`, 2026-10-05 | as `v2`, with `engine.world.Node` 2 and `engine.kinematics.Mover` 2 (their positions are `worldpos`, f64: [ADR-0053](../../docs/adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md)) | 300 | `8cdae985e86ab1d5` | `8cdae985e86ab1d5` | `engine.doc.LayerFile 1 -> 2`, `engine.doc.Patch 1 -> 2`, `engine.world.SaveObserver 1 -> 2`, `engine.world.TileProjection 1 -> 2` | `3be7b6fddba56eb3` |
| `v4` | `engine-host 0.0.1`, 2026-10-06 | as `v3`, with `engine.doc.LayerFile` 2 (each layer file names its record types' versions, [doc](../../docs/subsystems/doc.md#a-layer-says-which-versions-it-holds)), `engine.world.TileProjection` 2 and `engine.world.SaveObserver` 2 (their positions are `worldpos`) | 300 | `8cdae985e86ab1d5` | `8cdae985e86ab1d5` | `engine.doc.Patch 1 -> 2` | `3be7b6fddba56eb3` |
| `v5` | `engine-host 0.0.1`, 2026-11-18 | as `v4`, with `engine.doc.Patch` 2 (a journal patch names the client transaction it commits, [protocol](../../docs/subsystems/protocol.md#transactions-a-client-opens)) | 300 | `8cdae985e86ab1d5` | `8cdae985e86ab1d5` | none | `3be7b6fddba56eb3` |

**The continued hashes moved on 2026-11-19, once, by design** (`v1` and `v2` from `232aa2a53b31c9ac`, `v3` to `v5` from `c9b72a04d230351f`): engine-host's write-back sink now keeps the projections of the records each flush wrote current (`world::project_writeback`, roadmap S11), and the hash reads the projections; no loaded hash moved.

`v1` recorded `8a6d7d078e00bcbf` when it was written and was measured then to load to that same hash and run on to `65b302f6a95c001d`; its two migrations moved both, because the store's events now carry a payload version and the hash reads it. **Migrated, `v1` is exactly `v2`**: the same hash once loaded, which is also the hash `v2` recorded, and the same hash a second later. The migration produces what the current version writes, not merely something that loads.

**`Node` and `Mover` version 2 (2026-10-05) moved no loaded hash and every continued one.** A float32 position was always written as the exact double it widens to, so a version-1 record's position reads as the same `worldpos`, the document's JSON is untouched and the hash once loaded is what it was (`3d528309eea2b9df` for both). The two steps are named and rewrite nothing. What moved is the second after: the carts now integrate in f64 (`kinematics::integrate`), so where they are a second later, and what the write-back writes, differs in the last bits from the float32 run that measured `37645e758e706598`; both older saves then continued to `25aef5f85a9efe56` (and moved again on 2026-10-06, below). `v3` is the same world saved by that build, so its carts carry 300 ticks of f64 motion and its hashes are its own (its continued hash, `6ca572c1c0fa824b` then, moved on 2026-10-06 too). Like the others, its numbers are to be checked in the Linux container before they are trusted (step 3 below).

**`LayerFile`, `TileProjection` and `SaveObserver` version 2 (2026-10-06) moved no loaded hash and every continued one, and `v4` is the save they write.** Each is a step for every older save and rewrites nothing: a layer file with no type table loads as before ([doc](../../docs/subsystems/doc.md#a-layer-says-which-versions-it-holds)), and a float32 position's JSON is the double it widens to. What moved is the second after the load, and it is the projections: a tile that goes inactive in that second writes its records' positions as the document holds them, f64 (`TileProjection` 2), where it wrote the float32 each rounded to, and the carts have been moving in f64 since `Node` and `Mover` 2 — so `v1` and `v2` now continue to `232aa2a53b31c9ac` and `v3` to `c9b72a04d230351f`. That it is the projections and nothing else (the observers also move in f64 now) was checked: a build that rounded each projection's position back to float32 continued all three to their old hashes, `25aef5f85a9efe56` and `6ca572c1c0fa824b`. `v4` is the same world saved by this build: its state at tick 300 is `v3`'s to the hash — nothing the first 300 ticks wrote depended on the change — and so is the second after; what differs is its files, whose layers name their record types' versions and whose manifest names the three new versions.

**`Patch` version 2 (2026-11-18, roadmap A11) moved no hash, loaded or continued, and `v5` is the save it writes.** A journal patch now names the client transaction it is the commit of, 0 for every other write, so a commit retried after a failure that came after the journal finds its patch rather than applying it again. It is one more step for every older save and rewrites nothing: a patch with no `transaction` reads as 0, and nothing the world runs reads it. `v5` is `v4`'s world saved by that build, its state and the second after to the hash; what differs is its journal, whose every line names its transaction. Its numbers were measured on MSVC; the Linux container has not checked them yet (step 3 below).

### The resident save

The npc capability's record types (`engine.npc.Resident`, `engine.npc.Place`, [npc](../../docs/subsystems/npc.md)) are in the corpus through a save of their own, `v4-residents` (roadmap D23, 2026-11-17): the save format `v4` is written in, holding a world of 400 generated residents and their places on 64 m tiles, streamed round the replay test's walking and still observers and saved at tick 300, 61 files and 367 KB. It was written by `apps/engine_cli/tests/npc_replay_tests.cpp`'s helper, "save corpus: write the resident save when asked", which does nothing unless `ENGINE_SAVE_CORPUS_NPC_OUT` names the directory:

```powershell
$env:ENGINE_SAVE_CORPUS_NPC_OUT = "content/migration-corpus/saves/v4-residents"
build/msvc-debug/apps/engine_cli/engine_engine_cli_tests.exe -tc="save corpus: write the resident*"
```

It was meant to be `v2-residents` when the capability was built (in an environment that could not build engine-host or the store); by the time a machine that could wrote it, the format was `v4`'s, so it is named for that. It has no player, so it continues one second on its own. A build without the npc capability refuses it naming the first of its types the build does not have, which is `engine.npc.Place` and not `engine.npc.Resident` (measured in `msvc-no-ecs`, 2026-11-18), so the test lists both of the capability's types (`CorpusSave::needs`) and asks for one of them, as one without kinematics refuses the others naming `engine.kinematics.Mover`.

| Save | Written by | Formats it names | Loaded tick | Hash in its manifest | Hash once loaded | Migrations | Hash after one more second |
|---|---|---|---|---|---|---|---|
| `v4-residents` | `engine-host 0.0.1`, 2026-11-17 | as `v4`, with `engine.npc.Resident`, `Place` and `NpcState` 2 in place of the carts and places | 300 | `30fe42fed65a7a18` | `30fe42fed65a7a18` | `engine.doc.Patch 1 -> 2`, `engine.npc.Resident 2 -> 3` | `31278070c16babc9` |

Its numbers were measured on MSVC; the Linux container's are in the hand-back of the change that added it.

**`Resident` version 3 (roadmap S53) adds four properties no saved resident sets** — an override of its routine ([npc](../../docs/subsystems/npc.md#an-override)) — so it is one more step for this save, rewrites nothing, and is expected to move neither of its hashes; its document saves with the type at 3 in its layers' type tables and is the same otherwise, which the document case below holds. No save written at version 3 is in the corpus yet.

## The documents

The corpus's documents are the saves' own (roadmap D24, 2026-11-17): every save holds the document directory its version wrote, and `save_tests.cpp`'s case "document corpus: every save's document opens and saves to what this version writes" opens each **on its own**, as a session opens any document and not through a load, and saves it — [plan 03 §3.8](../../docs/plan/03-data-model.md#38-schema-evolution)'s "documents migrated on open and rewritten on the next checkpoint". A second save writes nothing new, and the first is held to what this version writes: `v3`'s document, written before a layer file named its record types' versions ([doc](../../docs/subsystems/doc.md#a-layer-says-which-versions-it-holds)), saves to `v4`'s committed document byte for byte, manifest and every layer file; `v1`'s, whose carts moved in float32, saves to what `v2`'s saves to; `v4`'s and `v5`'s save to themselves, and `v4-residents`' to itself but for `engine.npc.Resident`'s version in the type tables. The journal is left out of the comparison: it is the history of the run, not the document's content. Copies of these directories under a `documents/` of their own would hold the same bytes twice, so a document that is not a save's — one at a record-type version no save holds — gets a directory here when there is one to commit.

### `documents/renamed/` — a document written before a rename

A rename is an alias (roadmap D28, [doc](../../docs/subsystems/doc.md#a-renamed-type-or-field)), and this is a document written before one: `before/` holds three records of `engine.doc.test.Beacon`, each with a `title`, two glowing with a `power`, in a layer of 32 m tiles (`places`), and above it a single-file layer (`notes`) with a `Fact`, an override of one beacon's `title`, an override of another's glow, and an override of an object no layer defines that sets a `title`. Since then the type is `engine.doc.test.Marker` (`@alias("Beacon")`), its `title` is `label` and the glow's `power` is `strength` (`domain/doc/tests/doc_test_types.schema`). `after/` is what this version saves `before/` to: every definition and override in the new names, the type tables naming `Marker`, the orphan override's `title` kept as written (nothing says which type it is a property of) and reported by the load.

The test is `domain/doc/tests/rename_tests.cpp`, "the corpus's renamed document saves to the new names, byte for byte": it opens a copy of each directory as a document and saves it, and holds both to `after/`'s committed files byte for byte — the same bytes on every toolchain, since a layer file is canonical JSON whose numbers are the shortest text of their doubles. The types are the doc module's test types, not the engine's, because no engine type has been renamed yet; the document is the document format's, which is the same for every type. Both directories were written by the test's own helper, which writes nothing without its variable; `before/` is this version's save of the document in the old names with the type tables a build before the rename stamped (`engine.doc.test.Beacon` at version 1) put in by the helper:

```powershell
$env:ENGINE_DOC_CORPUS_RENAMED_OUT = "content/migration-corpus/documents/renamed"
build/msvc-debug/domain/doc/engine_doc_tests.exe -tc="rename: write the corpus*"
```

Its bytes were taken on MSVC; the Linux containers check them at the merge.

### Adding a version

When a change bumps a version a save names — a field added to the manifest's types, a store table migration, a record type's `@version` — the change also adds the save the new version writes, and the older saves stay:

1. Build, and write the current version's save with the test's own helper, which writes nothing without the variable:

   ```powershell
   $env:ENGINE_SAVE_CORPUS_OUT = "content/migration-corpus/saves/v<N>"
   build/msvc-debug/apps/engine_cli/engine_engine_cli_tests.exe -tc="save corpus: write*"
   ```

2. Run the corpus test and take the new save's numbers, and the older saves' new "once loaded" and "after one more second" hashes when the change moved them (a migration that adds a column moves the store's hash of every older save it migrates, and says so as a step).
3. Add a row to the table above and to `corpus()` in the test, with the same numbers, and check them in the Linux container (`tools/linux-build.ps1 -Test -Filter cli`) before committing: a hash that differs on one compiler is a determinism bug to fix, not a number to write down.
