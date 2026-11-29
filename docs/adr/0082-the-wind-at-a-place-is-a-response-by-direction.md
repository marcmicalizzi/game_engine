# ADR-0082: The wind at a place is the scene's wind times a response stored by direction

- **Status:** Proposed
- **Date:** 2026-11-28
- **Plan references:** docs/plan/05-simulation.md §5.15 (the capability inventory); docs/plan/13-reference-consumer-games.md §13.1 (shelter, drifts); roadmap W210, W214 to W219
- **Docs touched:** `docs/experiments/wind-among-obstacles.md`, `docs/experiments/wind-field-proposal.md`, `docs/experiments/wind.md` ("Not grounded here, and why")

## Context

The owner wants a wind that knows what stands in it: channelled through streets and passages, calm in a lee, quickened over a ridge (2026-11-28; the Toronto proof of concept's G-T73 and G-T72). Until now one wind blows over a whole scene ([ADR-0066](0066-one-scene-wind-and-a-sea-that-is-its-history.md)), uniform but for its gusts, and since W151 a host or a game moves it live: a key steps the mean by a Beaufort force at once, and a track or a climate veers it continuously. Its readers are the trees by instance, the grass by blade, each water body, the ears and each crown they voice, the media and a game. The grounding ([wind among obstacles](../experiments/wind-among-obstacles.md)) found the fast models that make such a field without solving the flow's momentum (Röckle's zones made mass-consistent, the terrain's closed forms), their faults, and that a solve costs seconds to minutes a square kilometre on a CPU and about a second on a GPU.

The alternatives weighed: **solve the field again whenever the wind changes** (it lags a key's step by the solve, spends the card whenever the wind veers, and makes a picture at a time depend on when a solve finished); **a field per frame on the card** (the same, every frame); **a hand-painted shelter map per scene** (no direction, nothing a building's edit updates); **per-reader rules** (S114's lee probes for the ears, a canopy factor for a pond: one private wind per reader, which ADR-0066 forbids); **a CFD solve per sector at build time** (tunnel grade, hours a block, out of reach of a session's edit).

## Decision

1. **The wind at a place is the free wind times the place's response**, and the response is **stored per direction sector** (16) **and scaled by the speed**, never solved again when the wind changes: the amplification factor of neutral flow round sharp-edged obstacles does not depend on the speed. A wind between sectors blends its two neighbours' responses in the world's frame. The response is a turned and scaled mean (a 3-vector over the free wind) and a factor on the turbulence.
2. **The field is derived data, built per tile from what the scene already says** — its collision boxes, its terrain and its vegetation — by the empirical diagnostic model made mass-consistent, content-addressed under `ddc/`, built on a worker at load or a tile's arrival on a miss, the same bytes on every toolchain. Two levels: a coarse terrain layer, a fine layer in sparse bricks only where an obstacle reaches. A 2.5-D slice at the pedestrian layer with a blending height a cell, not a 3-D field.
3. **One sampler every reader asks**, in `domain/gfx` beside `wind.h`: the free wind each reader takes today goes in, the wind here comes out. No reader keeps a private model of shelter once the sampler exists (S114's probes are retired by W217).
4. **A scene opts in.** With no field every reader draws exactly what it draws now, and its frame records, pipelines and memory are unchanged.
5. **The CPU reference is what every later form is held to** (a build on the card, a coarser grid, fewer sectors), as ADR-0080 holds the water's.

## Consequences

- A live wind costs a sample per reader where it changed, and reaches every reader in the frame it moves; the field's build is paid once per tile and cached.
- What the model does not have is said on its pages and stays out: thermal and stability-driven winds (a city's heat, a valley's night wind, the pressure-driven valley wind that blows against the wind above), moving and opening obstacles until a scene declares an opening (W219), the true strength of a corner stream and an isolated tree's wake (the diagnostic models' known faults).
- A scene's field is memory a tile holds: about 4 MiB a square kilometre of a dense city's fine layer, 61 KiB of a coarse layer, said by W215 on the fixtures and the proofs of concept.
- Forbidden: a reader with a private shelter rule; a field that depends on the frames before it or on the eye; a solve on the frame's path.

## Revisit when

A game needs winds slower than a city's heat lets a neutral response stand for (a still summer square), or a valley's own winds; an obstacle moves or opens during a session (a door, a vehicle); a GPU solve becomes cheap enough to solve per sector at a tile's arrival with momentum, not mass alone; or the sixteen sectors' blend is measured (W214) as too coarse for a street's channelling.
