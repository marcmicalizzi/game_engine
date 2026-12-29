# The proposed decisions, for one sitting

As of 2026-12-14 (the owner's answers to batch 92's questions), 34 ADRs are proposed. **32 have their decision built in whole or in part, so the tree already runs on them**; two have nothing built: 0047 (a licensing decision, nothing to build) and 0063 (a design). Each has an acceptance row in the [roadmap](../roadmap.md), which names what was built under it and what accepting it settles; the rows T344 to T366 were added on 2026-12-11 by roadmap T255, the other eleven were there before. Two were accepted on 2026-12-14: ADR-0088 (T371), and ADR-0087 as rewritten that day after the owner's answer, with one change of the owner's (T367). This page is the same list a line an ADR, because thirty-four decisions are a sitting and not a queue to be met one row at a time. The counts in this paragraph are that day's: the table has 39 lines on 2026-12-28.

Accepting is the owner's alone. Once the owner has said so, an acceptance is one commit: the ADR's `**Status:**` set to `Accepted` (the only edit an accepted ADR ever takes besides being superseded), its row in the [index](README.md) set the same, and its acceptance row closed `done` with the date and the owner's word. A decision the owner changes instead is a new ADR that supersedes this one.

This page is a snapshot; the live list is the roadmap's rows whose item begins `Accept ADR-`. `tools/docs-check.ps1` refuses a proposed ADR that a `done` row cites and no acceptance row names (T255), so a decision built and left without its acceptance row fails the documentation check rather than waiting unseen.

| ADR | The decision | Built under | Acceptance | Beyond the decision as built |
|---|---|---|---|---|
| [0038](0038-the-scheduler-owns-the-tick.md) | The engine's scheduler owns the tick; flecs runs each phase's systems inside it | S4 | S6 | Closes ADR-0028 decision 7 |
| [0039](0039-leases-and-proposals-beside-the-document.md) | Roles, leases and proposal layers are the protocol's, beside the document | A18 | A20 | |
| [0040](0040-the-tile-ring.md) | The world's tile ring is tier assignment over tiles, consumers in a declared order | W1 | W2 | |
| [0041](0041-a-save-is-a-log-then-files-written-in-place.md) | A save writes only what changed, as one log and then each file in place | D11 | D12 | |
| [0042](0042-a-save-is-the-store-the-document-and-the-drivers.md) | A save is the whole store, the document and the run's drivers; records follow their tile | D18, S18 | D19 | |
| [0043](0043-dunes-as-a-function-of-time.md) | The dunes are a function of time; the player's changes a bounded overlay | W26 | W27 | The owner's fly-through |
| [0044](0044-island-city-plan-and-building-grammar.md) | Island City is one whole-island plan, its buildings generated per lot, proxies first | P22 | P25 | After the fly-through over the proxies (P24) |
| [0045](0045-routines-are-data-with-a-closed-form.md) | Resident routines are data with a closed form, their tiers the capability's own pass | S13 | S14 | |
| [0047](0047-reference-games-are-licensed-apart-from-the-engine.md) | The reference games are licensed apart from the engine | Nothing to build | P17 | Licences, the trademark, counsel |
| [0048](0048-the-sky-is-a-providers-model-drawn-by-the-renderer.md) | The sky is a provider's model drawn by the renderer; no sky named draws what it drew | R55 | R56 | Its decision 5 superseded by 0056 |
| [0054](0054-the-tools-ui-is-dear-imgui-drawn-by-the-renderer.md) | The in-engine tools UI is Dear ImGui, drawn by the overlay pass | A34 | A35 | The narrowed decision; the authoring shell left to A36 |
| [0055](0055-the-muscle-line-tier-scheme-schedule-and-failure-semantics.md) | The muscle line tier's scheme, fixed schedule and failure semantics | C53, C54 | T344 | |
| [0056](0056-one-world-clock-and-the-days-length.md) | One world clock; the day's length in real seconds | R88 | T345 | Supersedes 0048's decision 5 |
| [0057](0057-ground-providers-expose-their-native-tile-source.md) | A ground provider exposes its native tile source | W67 | T346 | |
| [0058](0058-a-load-trusts-recorded-identities.md) | A load trusts the identities its derived data and a pack's manifest record | W75 | T347 | |
| [0059](0059-the-far-forest-is-the-renderers-per-world-tile.md) | The far forest is the renderer's, one prefix instance per world tile | R111 (in progress) | T348 | Decision 4, its casting, still owed |
| [0060](0060-generators-stay-in-domain-tagged.md) | Generators stay in `domain/`, tagged; one list the hosts link | T79 | T349 | Whether decision 3's rule, unenforced, stands as written |
| [0061](0061-a-tiles-meshes-arrive-with-the-tile.md) | A tile's meshes arrive with the tile, resident by reference | R142, G191 | T350 | |
| [0062](0062-the-machine-locks-have-a-line.md) | The machine locks have a line of tickets | T96 | T351 | |
| [0063](0063-memory-is-held-under-one-budget-and-by-travel.md) | Memory held under one budget and by travel; fast travel covered or shown | Design only (D39) | T352 | The whole design, before any of it is built |
| [0066](0066-one-scene-wind-and-a-sea-that-is-its-history.md) | One scene wind, and a sea that is a function of its history | W136 | T353 | |
| [0067](0067-blobs-by-sha256-and-checkpoints-by-the-git-on-path.md) | Blobs named by SHA-256; checkpoints by the git on PATH; a rollback a journaled edit | D13, D14 | T354 | |
| [0068](0068-the-traced-chain-holds-what-frames-asked-for.md) | The traced chain holds what frames asked for, shares at the cluster, packs what it keeps | R81 (stage 1 of 4) | T355 | Decision 1's start as 0078 superseded it; stages 2 to 4 |
| [0069](0069-a-connection-is-who-its-credential-says.md) | A connection is who its credential says; a credential is never in a URL | A4, A70 | T356 | |
| [0070](0070-a-door-is-a-kinematic-box-held-by-the-walker.md) | A door is a kinematic box placed at the tick, held by the walker | S91 (in progress) | T357 | |
| [0071](0071-a-host-reads-and-writes-only-under-its-roots.md) | A host reads and writes a client's paths only under its roots | T174 (in part) | T358 | Decision 9, the shell naming no path, is recommended and unanswered |
| [0072](0072-the-task-ledger-beside-the-document.md) | The task ledger beside the document, locked on every call; a person's item closed only by a human role | A23 | T359 | |
| [0073](0073-classes-travel-with-derived-data-and-policies-are-the-operators.md) | Content classes travel with derived data; a view policy is the operator's file | C61, C62, C64, C69 (in part) | T360 | Questions 2 and 3, proposed answers |
| [0074](0074-a-frame-past-its-capacity-keeps-by-size-on-screen.md) | A frame past its chain's capacity keeps by size on screen; a tie is never broken | R174 (in progress) | T361 | |
| [0076](0076-the-person-at-the-editor-is-its-own-page.md) | The person at the editor is the editor's own page, a seat | A52, A56 (the seat open) | T362 | Most of it before the seat is built |
| [0077](0077-kit-scripts-live-outside-the-repository.md) | A procedural kit's scripts live outside the repository | G41 (the tree as it is) | T363 | |
| [0078](0078-a-chain-past-its-budget-starts-at-its-floor.md) | A traced chain past its budget starts at its floor | W51 (stage 3) | T364 | |
| [0079](0079-world-sound-is-synthesised-from-world-state.md) | World sound is synthesised from world state, and nothing of it flows back | S110, S111 (stage 1) | T365 | |
| [0086](0086-the-film-push-on-a-falling-bed-capped-at-a-cell.md) | The film's push on a falling bed, the engine's own mend, capped at a cell | W260, W292, W299 | T366 | The cap's own decision (W299) |
| [0089](0089-a-dead-holder-is-known-by-a-mark-the-system-releases.md) | A device hold keeps a mark the system releases, and a dead holder's lock is broken at once | T387 (off unless asked for) | T388 | Its trial on one suite's hold log comes first |
| [0090](0090-the-frames-place.md) | A region a later frame reads is taken by the frame's place, never by its slot | R419, R420 (in progress) | T389 | Its two open questions: last frame's data at one frame in flight, and a fourth region for three |
| [0091](0091-a-standing-jump-feeds-the-foam.md) | A standing jump feeds the foam | W193 (off unless asked for) | T391 | ADR-0080's ninth decision in part: a second term beside its gate. Read with it: the gate passes 98.5 % of a running bore's loss on 0.1 m cells and none on 0.25 m |
| [0092](0092-between-two-rings-the-coarser-tile-carries-the-seam.md) | Between two rings the coarser tile meets the finer one's whole edge, so no tile is built again for a coarser ring's | W20 (off; built, not flown) | T421 | A flight off and on comes first (its bench said go on, 2026-12-25); supersedes part of 0050's decision 3 |
| [0093](0093-failed-beats-skipped-and-a-give-up-leaves-word.md) | A test that has failed never ends as a skip; a process that gives up on the GPU lock leaves word first | T423 (in progress) | T444 | Supersedes part of 0049's decision 5 |
