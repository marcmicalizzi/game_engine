# Pipelines before the first frame: a scene's list, made from what its content declares (R374, a design, 2026-12-11)

**Status: a design; stage 1 (R377) written in batch 92's day stage, built and its cases run in its night (2026-12-11).** What is written: the list as one function with the resolve's choice in one place, the sky's and the overlay's pipelines in the load's batch and `accumulate` in the registered passes' batch, the two counters (`after_first_frame`, `reloaded`, with Q1 built as this page assumes) and the salt ([renderer](../subsystems/renderer.md), "Where pipelines are created"). What is not: the whole list compiled from the scene file's read on the early pool, and the host capabilities' pipelines moved into it; section 7's stage 1 keeps them. Measured that night: the village salted cold at the default threads, 27.8 s a flight against the morning's 24.5 s, its batch beside the early compile and the gap before `main` and in the driver ([renderer](../subsystems/renderer.md), "Where pipelines are created"); the lamp-room's targets 1 to 4 at one, the default and six threads, and wind-street, are owed: the night's fifteen minutes of the card went to the cases. The sources and every figure it rests on are on [the grounding page](pipeline-compile-grounding.md); the decision it asks the owner to accept is [ADR-0087](../adr/0087-a-scenes-pipelines-are-made-before-its-first-frame.md) (proposed). It is a page of its own rather than a section of [the resolve's cold compile](resolve-cold-compile.md) because its subject is every pipeline a scene makes and the load's order, of which the resolve is the largest case; that page keeps the resolve's own measurements.

**The four targets** (the owner, 2026-12-10; their sources on [the grounding page](pipeline-compile-grounding.md#the-four-targets)): (1) a scene's whole list, cold from SPIR-V with empty caches, under 60 s on eight cores; (2) under 3 minutes on the six-core minimum machine; (3) no single pipeline over about 5 s; (4) a warm start under a second, and no pipeline ever created during play.

**The design in four sentences.** A scene's pipelines are a **function**, `scene_pipeline_list(facts, device, settings)`, of what its content declares, what the device is and the settings read at load; the renderer makes exactly that list and nothing else. The content build writes the declared **facts** as a derived node beside the scene's other derived data, and the load reads them before anything is uploaded. The whole list is compiled in **one batch, started when the scene file has been read, ended before the first frame**, and a counter of pipelines created after the first frame is held at zero as the frame loop's allocations are. The resolve's pixel classes become **small modules of their own**, because a fold at the driver cannot bound one pipeline's time and only a small module can.

## Where the tree is (read from the code at c97b90c5c)

- **The forest makes 65 pipelines from 22 modules**, 8.47 MB of SPIR-V of which the resolve module is 6.45 MB (batch 88's binary; batch 90's ladder read the same module at 6.78 MB, after R347's lamps). Warm they take 172 ms from the engine's cache ([the grounding](pipeline-compile-grounding.md#the-trees-own-figures)).
- **Fifty are made before the first frame**, in `SceneRenderer::create_pipelines`' batch and the frame passes' batch (`gfx::PipelineBatch`: the largest SPIR-V first, `gfx.pipelines.threads`, at most `gfx.pipelines.max_threads`, 8). **Fifteen are made where they are first needed**, outside any batch: the sky's five, the participating medium's five, the overlay's two, `accumulate`, the micromap bake, and the resolve, which the early compile makes. On a load all fifteen happen before the first frame is shown, but nothing guarantees it, and nothing counts a creation after it.
- **The early compile** (`systems/renderer/src/early_pipelines.cpp`) predicts **one** pipeline, the one-draw resolve, from the scene file and a worker's reads of the mesh files (sections 33 and 55, glTF extras, recipes, the pack's roles, records of earlier loads under `<ddc>/early/reflect`), and **refuses under `renderer.resolve.classes`**. Its prediction is a second copy of rules the renderer keeps elsewhere (`GpuScene`'s flags, `resolve_module`), held together by cases and a mismatch count.
- **The sixteen resolve modules are wrapper `.slang` files** (`#define` and `#include`) listed as `LARGE_FUNCTION_SOURCES` in `domain/gfx/CMakeLists.txt`, chosen by four facts (rays, water, layered ground, stochastic); six specialization constants and the diagnose word fold the rest at the driver (`resolve_specialization`, [gfx](../subsystems/gfx.md#specialization-constants)).
- **The engine's cache** is one file per vendor, device and driver under `<ddc>/pipeline-cache` that grows forever: the forest staging's root held 597 MB, read whole at every device creation.

## 1. What a scene's list is a function of

| Input | Known at | Examples | What it keys |
|---|---|---|---|
| **The content's facts** | the content build | water bodies and an open sea; a layered ground; materials that ask for stochastic sampling, projection, their own reflectance, transmission, a smooth reflection; foliage optics; alpha-tested materials (micromaps, the masked class); deformation (skins, flora motion, a deform pool); fires, lamps and props (the light cap, the hits' lamps); a sky; the participating medium; which pixel classes can occur | which modules, which specialization values |
| **The device** | load | mesh shaders, ray queries, cluster acceleration structures, opacity micromaps, the indexed vertex path, the bindless set's clamped capacity, the target formats | which tier's modules (the vertex path, the cascaded maps), the micromap key, the layout |
| **The settings that choose a pipeline** | load | the raster mode, the shadows mode, the bounce and its guide and memory, accumulation, `renderer.resolve.classes`, the frame passes (the linear-format resolve), the walker's trail, the water's shortcut, the diagnose bits | which passes exist, which modules and values |

**What can change during play, and what then happens so that target 4 holds:**

- **A tile streams in with a fact the list lacks** (a stochastic material no declared tile had). It is drawn with that fact's **fallback** (the plain sampling, no projection, the stand-in reflectance, opaque, one-sided; a water body undeclared draws as the untextured dielectric the module without water draws today), the event is counted (`pipelines.undeclared`) and **recorded** beside the facts, so the next start compiles it before its first frame. Never compiled in play. A streamed world declares the union of its tiles' facts at its own build (the tileset's index), so on the tree's scenes the count is zero and a case holds it there.
- **A tunable that keys a pipeline is a load setting**: it is read when the list is made, and a change during play is pending until the next list, which is made by a settings change behind a cover (a loading screen's progress, below), as a game applies a graphics option. A developer's flip through the protocol may re-create at once; the counter says so, and no measured run does it.
- **A hot-reloaded shader** re-creates the pipelines of the modules the edit reached. It is a developer's act, exempt from target 4 and counted apart (`pipelines.reloaded`).
- **A game that lights more than its scene declared** (lamps spawned past the cap) is drawn by the capped walk the declaration chose; a game declares its maximum in its scene.

## 2. Where the list lives

**The facts are a derived node; the list is a function of them.** The content build writes `<ddc>/scene-facts/<key>.json`: canonical JSON (`engine.scene_facts/1`, keys sorted, booleans, integers and names only), keyed by the hash of the scene file's bytes, the identity of every mesh file it names (a container's header hash, a glTF's bytes, a recipe's bytes, as `mesh_file_identity` forms them today), the material pack's identity, each tileset index's identity and `k_scene_facts_version`. It holds no float and no path of the machine, so it is **the same bytes from every toolchain**; the format is append-only, a reader ignores a field it does not know, and a fact it does not find is read from the content as today.

- **Who writes it**: `engine-content build-all` for a manifest that names a scene, and `engine-content facts <scene.json>`; a load that had to read the content itself writes it too, the way the early compile's reflect records are written today.
- **Who reads it**: the renderer, when the scene file has been read and before anything is uploaded; the facts go into `scene_pipeline_list`, which is the only place the renderer's own choice of modules and values is made, so the prediction and the creation cannot disagree. `engine-content pipelines <scene.json> --tier <name>` prints the list for review and for a test that holds its size.
- **Why the facts and not the list**: the list also depends on the engine's code (a new pass is a new entry) and on the device; facts depend only on content, so a facts record survives a new build of the engine and the list is recomputed in microseconds.
- **A scene with no record** (one never put through the content build, or whose content changed) is read as the early compile reads it today, on a worker, while the device is made; the list is compiled from what that finds, and the record is written for the next start.

## 3. The compile before the first frame

- **Order.** The device opens its cache; the scene file is read; the facts are read and the list made; **the whole list starts compiling at once on its own pool**, largest SPIR-V first, with two pipelines of one module placed apart (Detroit's finding: similar pipelines created together wait on the driver's shared work); the load reads and uploads beside it; the first frame waits for the batch's end. At target 1 the compile ends inside the forest's load (its scene file alone is 41 to 93 s), which is the early compile's overlap applied to the whole list.
- **Threads.** The width is the least of `gfx.pipelines.max_threads` (8), the processors less the load's own thread, and the compile's memory allowance over a compile's estimated peak (below). Epic's warning holds here: a compiling thread can take about 2 GB.
- **Progress the host can show.** The batch counts pipelines done and SPIR-V bytes done (two atomics); the startup trace gets a `pipelines` stage with its items; engine-view prints it, engine-host reports it in `render.load`'s progress, and a game's loading screen draws it.
- **Memory against the launch budget.** W47's start is to commit 9,200 to 11,000 MiB on Windows at the top setting ([the start](residency-manager-design.md#the-start)), and the forest's one cold resolve holds about 5.4 GB while it runs. The allowance is the budget less what the load holds when the compile starts; the estimate of a compile's peak is linear in its module's SPIR-V bytes, calibrated by R377's runs; with modules of under a megabyte the compile's peak is expected to be a few hundred MB a thread, which R377 measures and states.
- **The engine's cache and the driver's.** A warm start is every entry found in the engine's cache (`from_cache` equal to the count: the driver's own word, not a time). The driver's own disk cache is never touched and never relied on: it may hide a cold start, which is why the cold measure (below) salts the modules. **The engine's cache becomes per list** (R381): where the driver offers `VK_KHR_pipeline_binary`, each pipeline's binary is kept content-addressed under its key and the device's global key, and a start reads only the list's; otherwise one cache file per list and device, so the forest no longer reads 597 MB of every pipeline the root ever saw.
- **A second device or a driver update.** Each device and driver keeps its own entries, so a new driver (its header's UUID changes) or a second card compiles its list cold once, before its first frame, with the progress shown; target 1 bounds what that costs. A shipped cache for a known pair is left (section 6).

## 4. How each target is measured and held

| Target | Instrument | Machines | Where it is held |
|---|---|---|---|
| (1) the whole list cold under 60 s at eight threads | **A salt**: `ENGINE_SHADER_SALT=<nonce>` makes the shader library append one `OpSourceExtension` naming the nonce to every module before it is created (R205's method, which made both caches miss on the NVIDIA driver and changed nothing the driver compiled), with `ENGINE_PIPELINE_CACHE=0`; on NVIDIA also `__GL_SHADER_DISK_CACHE_PATH` pointed at an empty directory of the run's own (a per-process environment, [gfx](../subsystems/gfx.md#pipelines-created-in-parallel)). **Nothing in the driver's cache folders is deleted or touched.** Because creation feedback does not report the driver's internal hits, a salted run checks itself by time: its largest pipeline must take at least ten times its warm creation, or the run reports the salt as not honoured and gives no figure. The figure is the batch's wall at `gfx.pipelines.threads=8` | the development desktop (i9-10980XE, RTX 5090) | the merge's gate, one salted load a budget scene with a `cold list` row beside its frame budgets (R381); the list's size and each module's SPIR-V bytes held without a device in every test run, as the size table holds hot types |
| (2) the same under 3 minutes on six cores | the same run at `gfx.pipelines.threads=6`, its own list (the minimum machine's tier has no ray queries and no mesh shaders, so its list is the vertex path's and the cascaded maps') | the i7-980 with the Titan X, through `tools/package-tests.ps1`'s zip on the weekly GPU workflow; the GPU server beside it as an older CPU | weekly, reported, red over 180 s; the desktop-to-minimum ratio measured (it replaces the 3.5 the grounding could not source) |
| (3) no pipeline over about 5 s | the same runs: every creation's seconds, the batch's `largest_seconds`, the slowest named | all three | the gate's row fails naming the pipeline |
| (4a) warm under a second | the second start of one binary on one root: the device's cache read plus the list's creations, `from_cache` equal to the count | the desktop | an engine-view case loads a small scene twice and holds `from_cache == count` (a count, not a time); the gate's after-merge load reports the forest's seconds |
| (4b) nothing created during play | `Device`'s creation count read at the first frame; `load.pipelines.after_first_frame` and `reloaded` in the summary | every machine | `engine_view.frame_loop`, which already fails on an allocation in its second flight, fails on any pipeline created after the first frame, over its three path scenes and a streamed walk |

## 5. The modules

**Status, 2026-12-11 (R382, after R373's read).** R373's outcome was this section's third case, and the class turned out not to be the cut. The ground by its own module compiles in 17.0 s against 17.5 by the constant; only the sky gains (2.34 s to 0.49 on the village). [R382](resolve-build-up-ladder.md#the-compiles-seconds-by-term) read the ladder's and R373's creations for seconds. The driver's time follows the bytes and not the term: about 1.15 · S^1.5 + 18.3 · B^1.4 s, with S the SPIR-V handed in and B the fragment binary made, in MB (7 % rms over eighteen contained creations). So a 5 s pipeline is about 0.37 MB of binary from about 0.54 MB of SPIR-V.

Read against that, the predictions below fare as follows:

- **The rigid, masked and deformed modules** stand at 4 to 5 s, at the line: the village's three are 0.32 to 0.33 MB.
- **The ground** is 17 s measured as a module of 1.28 MB of SPIR-V. Below it is predicted at 0.75 MB, and R205 put about 40,000 instructions at 15 s.
- **The water and the wet** are far over. The water tier alone on a bare floor is 4.4 MB of binary.

The cut is therefore by declared facts (the water tier and the layered ground out wherever a scene's or a class's facts allow), not by class. The ground needs a split of its own (R384), and the water a division into passes by its parts (R380, recut). Roadmap rows R379 and R380 are reworded to that. The table and the paragraphs below are the design as it was written, kept as the record of what was predicted.

**Classes and features, each a small module by define.** The resolve's seven pixel classes ([renderer](../subsystems/renderer.md#the-resolve-by-pixel-class)) are the split; within a class, only the features that class can meet are module axes, and the scene-wide switches stay specialization constants, which fold cheaply inside a small module:

| Class | Module axes | Modules |
|---|---|---|
| sky | none | 1 |
| rigid | rays, stochastic | 4 |
| ground (the layered ground's material) | rays | 2 |
| masked (alpha-tested) | rays, stochastic | 4 |
| deformed | rays, stochastic | 4 |
| water | rays, the ground under the water | 4 |
| wet | rays, the layered ground | 4 |
| **every class** | | **23**, against the 16 one-draw modules today, plus the two classify modules that exist |

**What a scene makes.** The forest draws all seven classes with one combination each: its two resolve creations become the classify pass and **seven class pipelines**, so about **71** pipelines (78 where a frame pass draws the linear-format twins), against 65. A scene of one surface class (rigid meshes under a sky) draws its one class module fullscreen with no classify pass, which is today's count, about 35 on a small scene. Names come from one table: `resolve_<class>[_rt][_terrain][_stochastic]`, the wrappers generated in the build tree from a CMake table rather than kept as hand files, so a class or a feature is one line.

**Size, compile and build time (predicted, not measured).** A class module holds the pixel's decode, reconstruction and encode, the lights, and only its class's material and path. From R205's counts: the rigid, masked and deformed modules about 25,000 to 27,000 instructions and 0.5 MB of SPIR-V each, the ground about 40,000 (0.75 MB), the wet about 70,000, the water 110,000 to 125,000 (2 to 3 MB) until R380 splits it; the forest's seven together about 6 MB, as today's one. Each is compiled by slangc in seconds to a minute; the set's sum is of the order of today's 759 s, because each module repeats the shared path once. The guard is "absurd": the set over twice today's sum, or a module over the 4,096 MiB ceiling, is reported and stops the row.

**Target 3 is the hard one.** R205's traced module of 25,105 instructions took 11.2 s cold beside a build, so a 5 s pipeline is of the order of 10,000 to 15,000 instructions of the resolve's kind: the rigid, masked and deformed classes are near it, the ground over it, and the water far over it. The levers are the ones R205 named: the water's reflected hit shaded in a pass of its own and its tier chosen by a constant (R380), and for the ground its layered material; each is a frame cost to weigh, and the frame wins unless the owner rules otherwise (open question 3).

**For both of R373's outcomes** (tonight's row measures one class two ways; its figures land after this page):
- **The class module compiles in proportion to itself and draws its class no dearer than the class folded from the one module**: R379 builds every class as a module as above.
- **The class module draws its class dearer**: the class's module is made **specialised offline** instead, the one module with the class's constant frozen and the dead code removed before the driver sees it (MJP's part 2 suggests an application may run such a specialisation step of its own), so the driver is handed the program its own fold would have produced and only the digestion is gone. If that still draws dearer, the difference is the driver's on a smaller program, the frame wins, and target 3 waits on the owner.
- **The class module compiles no faster than the fold**: the driver's time then follows the program and not the module handed to it, and only less program per pipeline helps: R380's passes for every class over 5 s.

**The developer's loop.** An edit to a shared include (`material.slang`) recompiles the modules that include it, 23 small ones instead of 16 large, with the 277 s module gone; an edit to one class's own file reaches its modules alone. A running engine-view reloads them and re-creates their pipelines on the batch's threads (`reloaded`, exempt from target 4).

## 6. Options weighed

| Option | Taken or left | Why |
|---|---|---|
| An unoptimised pipeline first (`DISABLE_OPTIMIZATION`, or a library's fast link) and the optimised one swapped in | **Left** | The optimised pipeline would be created during play, which target 4 forbids as the owner stated it; the library proposal's vendors estimate a fast link up to about 50 % slower, a frame cost the forest's 9 ms resolve cannot carry. Every vendor recommends it (sources 1, 5, 12), so it is the first thing to reopen if target 4 is relaxed. |
| Graphics pipeline libraries | **Left** | They pay where many state combinations share stages; the engine's lists are fullscreen draws and compute passes with few states, its cost is the fragment shader itself, and compute is not covered. |
| Shader objects | **Left** | No ray tracing, graphics only within dynamic rendering, state all dynamic, and binaries as device-bound as a cache: nothing over pipelines compiled up front. |
| Recorded and replayed state (Fossilize, a state object database) | **Taken in part** | The run records what it found undeclared and the next start compiles it; the authority stays the declared list. Fossilize (MIT) remains a possible aid for reproducing a driver fault, not a dependency. |
| A cache shipped with content | **Left for shipping; taken for the engine's own roots** | A cache is one driver's and one device's; ASD needs D3D12 and a store. `VK_KHR_pipeline_binary` is taken to keep and load a list's pipelines exactly (R381). |
| Specialization constants for the class | **Left for the cold compile; kept for the frame's switches** | The ladder: the fold costs the whole module's digestion. |
| Compile at first use, skipping the draw (Epic's default) | **Left** | Target 4. |
| Work graphs | **Left** | D3D12 only; the classify pass already does what the case study's third option does. |
| Offline specialisation of the one module per class | **Taken if R373 needs it** | Section 5. |

## 7. Stages, a night each

| Row | What | Acceptance |
|---|---|---|
| **R377** | The scene's list before its first frame, and the count after it: `scene_pipeline_list` from today's rules (the early compile's and `create_pipelines`' choices in one function), the whole list in one batch from the scene file's read, the fifteen made at first use moved into it, `after_first_frame` and `reloaded`, `ENGINE_SHADER_SALT` | On a small scene with no water and no layered ground (the row names it from `content/test-scenes`): cold and salted, the list under 60 s at eight threads and at six, its largest pipeline named; warm, every creation from the cache and the start under a second; `engine_view.frame_loop` holds zero creations after the first frame; a case holds the created set equal to the list on scenes with water, layered ground, stochastic materials and the classes on |
| **R378** | The scene's facts at the content build, the record read at load and written by a load that had none, a streamed tile's undeclared fact drawn by its fallback, counted and recorded | The forest staging's record built by `engine-content`; a load with it opens no mesh file for its prediction and mismatches nothing; a case streams a tile with an undeclared stochastic material, counts one, and the next load compiles it before its first frame |
| **R379** | The resolve's classes as modules of their own, by R373's verdict; one class drawn fullscreen where a scene has one | The forest's cold list salted at eight threads with each class's seconds; the frame at the owner's settings within 0.05 ms of the one draw, interleaved; slangc's sum and peaks reported; every class but water and wet under 5 s, or the page says which is over and by how much |
| **R380** | The water and the wet ground under 5 s: the reflected hit shaded in a pass of its own, the tier by a constant | Both pipelines under 5 s cold on the desktop; the water class no dearer at the owner's settings, by a pair |
| **R381** | Held at the merge and on the minimum machine; the cache by list | The gate's cold-list rows; the i7-980's weekly figure; the forest's warm start reading only its list; the desktop-to-minimum ratio measured |

## Open questions for the owner

1. **Target 4's edges**: a developer's tunable flip and a shader hot reload re-create pipelines in play, counted apart and never in a measured run. Is that the rule?
2. **An undeclared fact at stream-in** draws its fallback for the rest of the session (wrong where it matters, the water most) rather than compiling in play. Acceptable, given the tree's scenes are held at zero?
3. **Target 3 against the frame**: if the water or the layered ground reaches 5 s only through passes that cost frame time, which wins? This page assumes the frame (R205's rule) until told.
4. **A settings change during play** (shadows mode, classes, an HDR output) applied behind a cover while the new list compiles: acceptable, as a game applies a graphics option?
5. **The minimum machine's run**: a salted cold list each week takes the i7-980 runner for minutes of its time; is that its use? Its list is its own tier's, not the RTX 5090's.
6. **ADR-0087**, proposed: a scene's pipelines are a function of its declared facts, the device and its load settings, made whole before the first frame, and never in play.
