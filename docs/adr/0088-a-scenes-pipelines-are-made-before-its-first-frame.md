# ADR-0088: A scene's pipelines are a function of what it declares, made whole before its first frame and never during play

- **Status:** Proposed
- **Date:** 2026-12-11
- **Plan references:** docs/plan/08-toolchain.md §8.4; docs/plan/07-content-pipeline.md §7.2 (derived nodes); docs/plan/11-performance-principles.md; roadmap R374, R377 to R381
- **Docs touched:** `docs/experiments/pipelines-before-the-first-frame.md` (the design), `docs/experiments/pipeline-compile-grounding.md` (the sources), `docs/plan/08-toolchain.md` §8.4 (a status note)

## Context

A forest frame creates 65 pipelines; fifty in batches before the first frame, fifteen where they are first needed, and the resolve through an early compile that predicts that one pipeline from the scene file by a second copy of the renderer's rules. Cold, the resolve alone is about 95 s on the development desktop, and a fold made at the driver by a specialization constant still costs 37 s for a pipeline of 0.14 MB, because the driver digests the whole 6.8 MB module first (the coordinator's ladder of 2026-12-10). Nothing counts a pipeline created after the first frame.

The owner set four targets on 2026-12-10: a scene's whole list cold under 60 s on eight cores and under 3 minutes on the six-core minimum machine, no pipeline over about 5 s, a warm start under a second and no pipeline ever created during play. Published practice splits two ways: compile everything before play (Detroit's port, Epic's precaching, Qualcomm's guide, Microsoft's Advanced Shader Delivery), or start with a generic or unoptimised pipeline and swap the optimised one in later (NVIDIA's and AMD's guides, the graphics pipeline library proposal). The second creates pipelines during play. A future reader who meets an engine that refuses to compile a missing pipeline on demand, and draws a fallback instead, would be surprised without this record.

## Decision

1. **A scene's pipelines are one list, `scene_pipeline_list(facts, device, settings)`**: a function of the facts its content declares, the device's tier and features, and the settings read when the list is made. The renderer creates exactly the list's entries, and its choice of modules and specialization values is made in that function and nowhere else.
2. **The facts are a derived node written by the content build** (`<ddc>/scene-facts/<key>.json`, canonical, append-only, the same bytes from every toolchain), keyed by the scene's bytes and the identities of what it names. A load that finds none reads the content as the early compile does today and writes it.
3. **The whole list is compiled in one batch that starts when the scene file has been read and ends before the first frame**, with progress a host can show and a width bounded by the processors and by the launch's memory budget.
4. **No pipeline is created after the first frame.** A fact that arrives undeclared (a streamed tile's) is drawn with its fallback, counted and recorded so the next start compiles it; a setting that keys a pipeline is a load setting, applied by a new list behind a cover. A shader hot reload, and a developer's change through the protocol, are exempt and counted apart. The count of creations after the first frame is held at zero by the frame-loop case, as its allocations are.
5. **A pipeline's cold time is bounded by the size of the module it is made from**, not by a specialization constant: the resolve's pixel classes become modules of their own, and constants remain for the frame's switches inside a small module.

## Consequences

- The early compile's prediction and the renderer's creation can no longer disagree; the mismatch count and its cases become a case that the created set equals the list.
- The content build owns one more derived node, and a streamed world's build declares the union of its tiles' facts.
- The fifteen pipelines made at first use move into the batch; the sky, the medium and the bakes no longer create while drawing.
- A graphics option that keys a pipeline cannot change silently in play; a host applies it as a settings change.
- The background swap to an optimised pipeline, which every vendor recommends, is forbidden while target 4 stands.
- The engine's pipeline cache is kept by list rather than as one file that grows forever (the forest's root held 597 MB).
- Counts and sizes are held without a device in every test run; cold and warm seconds at the merge and weekly on the minimum machine (the design's section 4).

## Revisit when

- The owner relaxes target 4 (then an unoptimised-first swap becomes the first option to reopen).
- A pixel class cannot reach about 5 s without costing the frame, and the owner rules for the frame (target 3 then names its exceptions).
- The engine gains a backend or a store where precompiled pipelines are delivered per driver (D3D12's Advanced Shader Delivery), or `VK_KHR_pipeline_binary` and its global key prove unreliable across driver updates.
