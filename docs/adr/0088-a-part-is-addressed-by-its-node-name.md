# ADR-0088: A part of a placed mesh is addressed by its node's name, and changed by a record of its own

- **Status:** Proposed
- **Date:** 2026-12-11
- **Plan references:** docs/plan/03-data-model.md §3.2–3.3 (records, layers, the merge); roadmap G225, G293
- **Docs touched:** `docs/experiments/named-parts-edited-by-name.md` (the design this records), `docs/roadmap.md` (G293 to G296), `docs/subsystems/assets.md` ("Named parts")

## Context

G225 keeps a glTF's named nodes through the content build as **parts**: a container records each part's node index, name and `extras`, and which clusters are its at every level of the DAG. G293 asks for the document to move, hide or re-material one part of one placement without re-exporting the file. That needs an address that a record holds and that still means the same part after the file is exported again.

A glTF references objects by their index in its arrays; a node's name is optional and may repeat (glTF 2.0 §3.3). `KHR_animation_pointer` targets properties by JSON pointers whose examples are index-based, which is sound inside one file and stale across a re-export that reorders nodes. OpenUSD addresses prims by a path of names and needs a relocate to survive a rename; Unity targets an override by an id the importer derives, which a rename changes (its issue tracker, Won't Fix). The sources and what each gets right are on the design page.

The alternatives were the node's index, its name, a path of ancestor names, and a key inside `extras`. Every one fails under some re-export; they differ in whether the failure is silent. An index is stable under a rename and **silently names another node** under a reorder. A name is stable under a reorder and fails **loudly** under a rename (the override names nothing and is reported). A path fails under the rename of any ancestor as well. An `extras` key would make the engine interpret `extras`, which G225 keeps as the author's text and never reads.

The document composes by id and property only (ADR-0002); its merge is per object and per property. An override kept as a property of the placement would make two authors' edits to two parts one property changed on both sides, a conflict that keeps one side's work.

## Decision

1. **A part is addressed by its node's name**, byte for byte as the container stores it, resolved against the part table of the placement's mesh when the document is read. **Never by its index.** A name that no part of the mesh carries, or that two carry, is not resolved: the override is left out and counted with its reason, and nothing is drawn differently. No path of names and no `extras` key is matched until a decision supersedes this one.
2. **An override of a part is a record of its own**, `engine.scene.PartOverride`, whose `$parent` is the `MeshPlacement` it changes and whose `part` property is the address. Its id is a function of the placement's id and the part's name alone (`part_override_id`), so two authors who override one part create one object, and two who override two parts create two. Renaming the part an override names is a delete and a create.
3. **Two overrides of one part of one placement** (possible only through hand-written ids) are a validation finding; the reader takes the smaller id and counts the other.

## Consequences

- A re-export that reorders nodes leaves every override where it was; one that renames a node leaves its overrides unresolved and named in `render.load`'s `parts_left_out`, and the mend is a document edit with an undo. A file whose node names repeat cannot be overridden on those nodes until paths are added.
- An exporter that wants overrides to survive its renames gives each node a stable name (Toronto's `o<OBJECTID>`).
- Two authors' edits to different parts of one placement merge with no conflict; their edits to different properties of one part merge with none once the doc merge takes a record both sides created with the same type and parent property by property (the design page's question 1).
- Nothing in this decision touches the renderer's structs or shaders; how an override is drawn is the design page's (a placement split at load) and can change without this ADR.

## Revisit when

- A file the engine has to override has node names that repeat under different parents (paths), or an exporter the project depends on cannot keep names stable across exports.
- glTF gains a ratified way to give a node a stable identity across exports.
- The document model gains a composition arc over content, which would make an override an opinion composed over the file rather than a record read beside it.
