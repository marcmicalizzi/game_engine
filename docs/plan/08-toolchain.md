# 08 — Build, Toolchain, and Dependencies

Third-party status and licenses below were verified against upstream repositories and vendor documentation on 12 September 2026.

## 8.1 Language

**Runtime core: C++20**, with C++23 features where both MSVC and Clang support them.

Reasons: the graphics, physics, and RT ecosystem is C++; agents have their largest corpus of relevant engine code in C++; Slang, Jolt, DirectStorage, meshoptimizer, and the NVIDIA SDKs are C++-first.

Mitigations for agent-written C++, since memory safety is the primary hazard:
- CI builds with clang-cl and AddressSanitizer/UndefinedBehaviorSanitizer; warnings as errors.
- Banned-pattern linting: raw `new`/`delete`, C arrays, unchecked indexing outside audited hot loops. *(Status, 2026-12-11: raw `new`/`delete` is `tools/lint.ps1`'s `raw-new`; C arrays and indexing are counted on roadmap T15, which says why a text lint cannot tell the fault from the rest. 2026-12-23: a C-array parameter is its `c-array-parameter`, and what only the compiler sees is counted by module, below.)*
- Spans and views at module boundaries; code generation for all serialization.
- Fuzz tests on every parser and protocol handler.
- Track sanitizer findings per thousand lines of agent-written code per phase.

**This is decided, not open.** C++ is the project owner's language and is as close to the hardware as the project needs. Rust was considered for compiler-enforced memory safety in agent-written code and rejected on ecosystem and ownership grounds; the mitigations above carry that weight instead. Inline assembly is not planned: intrinsics and ISPC cover SIMD, and any asm block must come with a benchmark proving the compiler could not get there.

**No C++26 static reflection.** As of September 2026 only GCC 16 ships it, behind a flag; Clang and MSVC do not. Schema code generation is the path ([02-architecture §2.5](02-architecture.md#25-repository-organization-for-agent-comprehension)).

**A C-array parameter is refused** (roadmap T15, 2026-12-23). `f32 values[4]` in a parameter list is an `f32*`: the 4 is a comment the compiler ignores, a caller may pass two, and no bounds check in a debug build sees it. It is the one C array a text lint can tell from the rest by its shape, so it is `tools/lint.ps1`'s `c-array-parameter`, over engine code (not tests, benches or tools), with the marker `// engine-lint: allow-c-array-parameter <reason>`. What carries the length instead:

- `const T (&name)[N]` where every caller passes a whole array of that length, which is most of them. The call sites do not change, and a shorter array does not compile.
- `std::span<const T, N>` where a caller passes part of something longer: a row of a flat index buffer, the first three of a four-channel texel, the eight frustum corners at the head of a buffer of sixteen. The call says which part (`std::span(texel).first<3>()`), and MSVC's debug library checks its subscripts, which a reference to an array does not get.

The rule found 117 lines in 48 files, all of them parameters (a second scan, which followed the parentheses across whole files, found no other), and every one is mended: no marker, no `Pending` list. Every mend is a signature and its call sites; the call sites that would not compile are the ones where the bound had been only a comment, among them a normal map's three channels given a texel of four, and a PNG chunk's four letters given a literal of five characters. The rule reads lines, so it does not see an unnamed array parameter (`void f(f32[4])`), a list broken inside its bounds, or the rarer spellings its comment names; the tree has none of them.

**What only the compiler sees, counted** (roadmap T15, 2026-12-23). Clang's `-Wunsafe-buffer-usage` names every subscript and every step of a pointer or a C array, the places where no bounds check looks. A count of it was taken over the engine's 603 sources as `linux-clang-debug` compiles them (Clang 18.1.3, x86-64-v3, after the mends above), tests, benches, third-party and generated code left out: **13,278 places in 86 modules**. `tools/unsafe-buffer-count.ps1` makes the table from a build log and says how to take one; no preset carries the flag. This log is a front-end-only pass and not a build: each source's command from `compile_commands.json`, without `-Werror` and its outputs, with `-fsyntax-only -fno-caret-diagnostics -Wno-everything -Wunsafe-buffer-usage -Xclang -fsafe-buffer-usage-suggestions` in place of `-c`, by a runner that is not committed.

- A place is counted once however many sources include it. Clang 18 names the variable for a local or a parameter, which is what tells a pointer's subscript from a C array's; a member's, an element's or an expression's subscript it leaves unnamed. It has no word for a call of an unsafe library function (`memcpy`): that column is zero because the compiler does not look, and a later Clang will fill it.
- A subscript by a constant inside a known bound is counted like any other (Clang 18 excepts only a literal zero), and so is one through a reference to an array. The count is therefore an upper bound on what needs a hand.
- It is what Linux compiles: a source or a branch only Windows builds is not in it, and `foundation/webview` is absent whole.

| Module | sites | arithmetic | pointer [] | array [] | unnamed [] | other |
|---|---:|---:|---:|---:|---:|---:|
| `systems/doc_scene` | 2 | 0 | 0 | 2 | 0 | 0 |
| `domain/materials` | 3 | 0 | 1 | 0 | 2 | 0 |
| `foundation/content_class` | 4 | 2 | 0 | 2 | 0 | 0 |
| `foundation/io` | 4 | 3 | 0 | 1 | 0 | 0 |
| `systems/npc` | 5 | 0 | 0 | 1 | 4 | 0 |
| `foundation/net` | 6 | 2 | 2 | 2 | 0 | 0 |
| `foundation/tunables` | 6 | 6 | 0 | 0 | 0 | 0 |
| `apps/engine_host` | 7 | 0 | 4 | 1 | 2 | 0 |
| `core/base` | 7 | 3 | 1 | 3 | 0 | 0 |
| `foundation/input` | 7 | 3 | 0 | 4 | 0 | 0 |
| `apps/engine_image` | 8 | 0 | 8 | 0 | 0 | 0 |
| `domain/litter` | 9 | 7 | 0 | 1 | 1 | 0 |
| `apps/engine_cli` | 10 | 0 | 10 | 0 | 0 | 0 |
| `domain/physics` | 11 | 0 | 1 | 3 | 7 | 0 |
| `systems/muscle_sim` | 11 | 0 | 0 | 11 | 0 | 0 |
| `domain/sky` | 12 | 0 | 0 | 12 | 0 | 0 |
| `domain/soil` | 12 | 1 | 0 | 11 | 0 | 0 |
| `domain/wetland` | 12 | 2 | 0 | 9 | 1 | 0 |
| `core/json` | 13 | 11 | 0 | 2 | 0 | 0 |
| `apps/mcp_bridge` | 14 | 9 | 4 | 1 | 0 | 0 |
| `domain/routes` | 14 | 7 | 0 | 7 | 0 | 0 |
| `foundation/hotload` | 14 | 3 | 8 | 2 | 1 | 0 |
| `apps/engine_input` | 15 | 0 | 9 | 0 | 6 | 0 |
| `domain/deadwood` | 15 | 2 | 0 | 10 | 3 | 0 |
| `foundation/store` | 16 | 11 | 4 | 1 | 0 | 0 |
| `core/ids` | 18 | 1 | 2 | 4 | 11 | 0 |
| `foundation/scripting` | 18 | 3 | 9 | 5 | 1 | 0 |
| `foundation/profiler` | 19 | 6 | 0 | 11 | 2 | 0 |
| `core/log` | 20 | 7 | 0 | 3 | 10 | 0 |
| `core/math` | 20 | 0 | 0 | 0 | 20 | 0 |
| `domain/protocol` | 21 | 6 | 1 | 11 | 3 | 0 |
| `domain/doc` | 24 | 10 | 9 | 4 | 1 | 0 |
| `foundation/bench` | 28 | 10 | 3 | 15 | 0 | 0 |
| `systems/scatter` | 30 | 8 | 0 | 21 | 1 | 0 |
| `domain/events` | 31 | 15 | 2 | 1 | 13 | 0 |
| `domain/content_build` | 32 | 7 | 2 | 14 | 9 | 0 |
| `core/jobs` | 38 | 5 | 2 | 0 | 31 | 0 |
| `systems/muscle` | 39 | 1 | 0 | 37 | 1 | 0 |
| `domain/water_state` | 40 | 7 | 20 | 0 | 13 | 0 |
| `foundation/window` | 44 | 0 | 1 | 37 | 6 | 0 |
| `systems/world` | 44 | 6 | 0 | 1 | 37 | 0 |
| `core/memory` | 45 | 3 | 13 | 18 | 11 | 0 |
| `core/schema` | 50 | 12 | 5 | 24 | 9 | 0 |
| `systems/scene_collision` | 59 | 6 | 0 | 34 | 19 | 0 |
| `domain/anim` | 61 | 31 | 17 | 4 | 9 | 0 |
| `domain/dwellings` | 62 | 0 | 0 | 42 | 20 | 0 |
| `core/profiling` | 63 | 12 | 6 | 8 | 37 | 0 |
| `domain/tileset` | 65 | 22 | 5 | 13 | 25 | 0 |
| `domain/scene_gen` | 72 | 15 | 4 | 38 | 15 | 0 |
| `domain/nav` | 73 | 13 | 10 | 10 | 40 | 0 |
| `domain/bridges` | 81 | 0 | 14 | 52 | 15 | 0 |
| `domain/cover` | 81 | 3 | 0 | 61 | 17 | 0 |
| `systems/volumetrics` | 81 | 1 | 7 | 37 | 36 | 0 |
| `apps/engine_editor` | 82 | 3 | 3 | 35 | 41 | 0 |
| `core/hash` | 92 | 4 | 13 | 21 | 54 | 0 |
| `domain/wind_field` | 94 | 2 | 14 | 13 | 65 | 0 |
| `domain/matgen` | 101 | 0 | 2 | 78 | 21 | 0 |
| `core/platform` | 116 | 31 | 25 | 36 | 24 | 0 |
| `domain/ruins` | 127 | 0 | 4 | 110 | 13 | 0 |
| `domain/village` | 134 | 0 | 0 | 106 | 28 | 0 |
| `systems/water_live` | 135 | 8 | 15 | 40 | 72 | 0 |
| `domain/sim` | 146 | 34 | 20 | 15 | 77 | 0 |
| `core/containers` | 150 | 81 | 9 | 0 | 60 | 0 |
| `systems/animation` | 158 | 28 | 78 | 34 | 18 | 0 |
| `domain/channels` | 169 | 21 | 71 | 63 | 14 | 0 |
| `systems/water` | 169 | 6 | 0 | 158 | 5 | 0 |
| `domain/city` | 173 | 9 | 0 | 54 | 110 | 0 |
| `systems/world_sound` | 186 | 4 | 6 | 102 | 74 | 0 |
| `domain/texture` | 202 | 52 | 61 | 73 | 16 | 0 |
| `domain/assets` | 210 | 32 | 43 | 53 | 82 | 0 |
| `domain/atlas` | 230 | 4 | 12 | 116 | 98 | 0 |
| `domain/terrain` | 232 | 0 | 2 | 28 | 202 | 0 |
| `domain/audio` | 248 | 38 | 82 | 50 | 78 | 0 |
| `foundation/image` | 260 | 27 | 78 | 79 | 76 | 0 |
| `domain/caves` | 283 | 1 | 18 | 186 | 78 | 0 |
| `domain/structures` | 314 | 3 | 19 | 207 | 85 | 0 |
| `domain/walls` | 350 | 4 | 41 | 298 | 7 | 0 |
| `apps/engine_view` | 427 | 25 | 44 | 93 | 265 | 0 |
| `domain/flora` | 445 | 8 | 10 | 295 | 132 | 0 |
| `apps/engine_content` | 493 | 54 | 192 | 167 | 80 | 0 |
| `domain/rocks` | 675 | 3 | 15 | 535 | 122 | 0 |
| `domain/geometry` | 680 | 72 | 102 | 338 | 168 | 0 |
| `domain/landform` | 786 | 11 | 651 | 76 | 48 | 0 |
| `domain/tissue` | 814 | 61 | 132 | 467 | 154 | 0 |
| `domain/gfx` | 850 | 36 | 111 | 379 | 324 | 0 |
| `systems/renderer` | 2251 | 207 | 299 | 733 | 1012 | 0 |
| **all** | 13278 | 1151 | 2356 | 5629 | 4142 | 0 |

**Holding it as an error, a module at a time** (a proposal; roadmap T434). The warning is reported wherever a header is included, so a module can hold it only when the headers it includes hold it too. As the tree stands four could today: `core/time`, `domain/ecs`, `systems/audio_system` and `systems/kinematics`, whose sources and everything of the engine they include have no such place. `foundation/gpu_lock` and `domain/authored` have none of their own and are held back by headers. The order that follows (how many modules a header stands in the way of, and how many of a module's places are in its headers, are a side count over the same log, which the tool does not print):

1. **The headers of `core/containers` (150 places), `core/hash` (92) and `core/math` (20).** They stand in the way of 82, 69 and 64 other modules, which cannot move before them. These are the audited loops the ban always meant to except: the containers' own storage is where the bounds are checked for everybody else, so most of it is wrapped in Clang's `#pragma clang unsafe_buffer_usage begin` and `end` (Clang 18 honours them), a region at a time and with its reason, not rewritten.
2. **The modules under about twenty places**, fewest first as the table has them, lower layers before higher.
3. **The headers of `domain/scene_gen`, `domain/geometry` and `domain/gfx`**, which 28, 11 and 14 modules read; `gfx`'s 526 are chiefly the CPU side of its shaders' arithmetic (film formation, the display transform, the water's flux), three- and four-element arrays.
4. **The large modules last**, `systems/renderer` after `domain/gfx`, each as a row of its own, and `domain/landform` early among them: 651 of its 786 are one habit, a grid's `data()` taken into a raw pointer and read by cell.

The switch would be one keyword on `engine_module()` and `engine_app()`, off unless written, which adds `-Wunsafe-buffer-usage` to that target alone under Clang, where `ENGINE_WARNINGS_AS_ERRORS` already makes it an error; its name is not dealt. A module that writes it cannot go back without the diff saying so, which is what makes the count only fall.

## 8.2 Gameplay and scripting layer

Decision deferred to experiment **E7**. Candidates:

| Option | For | Against |
|---|---|---|
| C++ hot-reload modules (gameplay DLLs, unity builds) | One language, no FFI, maximum performance | Slower iteration; agents must get memory safety right |
| Luau (typed Lua, MIT, weekly releases) | Gradual typing, sandboxed, tiny, fast, built for many authors | Weak for performance-heavy systems |
| C# (.NET hosted) | Strong typing, large corpus, tooling | Runtime size, GC pauses, interop cost |

Recommendation to test: C++ for systems, **Luau for content logic** (quest conditions, dialogue logic, NPC routines), and **declarative data** for the bulk (state machines, quest graphs, behavior trees as document objects). Declarative-first is the agent-native choice: diffable, validatable, and no compiler in the loop.

**Status (2026-09-24): the Luau third of E7 is built and measured; the other two thirds are not** ([scripting](../subsystems/scripting.md), [write-up](../experiments/e7-luau-spike.md)). `foundation/scripting` embeds Luau 0.739 as an optional capability in the shape this section recommends: a script is a file of named functions over **read-only** document state that return **data**, and mutation stays a schema-typed command ([03 §3.3](03-data-model.md#33-transactions-diffs-and-merges)). The host is a sandbox (no io, os, debug or loadstring; no wall clock; randomness only from a seed the caller passes), a memory limit enforced in the VM's allocator, a **step** budget enforced in its interrupt — counted, not timed, so it is deterministic and a replay cannot diverge on a slow machine — bindings generated from the schema descriptors rather than written per type, hot reload that keeps the last good chunk, and a `.d.luau` type file emitted from the same descriptors. What the spike settles is what Luau costs the engine and what the type file buys an agent; the numbers are in the write-up. What it cannot settle alone is E7's question, which is a comparison: **the same gameplay feature in C++ hot-reload and in C#, with agent error rate and iteration time across all three**, is still to do. The write-up recommends building the C++ hot-reload arm next — the engine needs gameplay DLL reloading for systems anyway, so it is not throwaway — and **deciding C# from its results rather than building it**: the plan's own case against C# (a second runtime and garbage collector beside the engine's heap, runtime size, interop per call) is what the Luau numbers make concrete, and C# earns a build only if both other arms fail on agent error rate. That recommendation is the owner's to accept.

**Status (2026-10-10): the C++ hot-reload arm is built and measured on the same feature** ([hotload](../subsystems/hotload.md), [write-up](../experiments/e7-luau-spike.md#the-c-hot-reload-arm)). `foundation/hotload` is an optional capability: a game module is a shared library built by `engine_game_module()` (unity build, hidden visibility, the engine's flags) that links no engine library and reaches the engine only through a table of function pointers — the heap, the log, the host's clock, and read-only views of schema objects by descriptor, resolved once at load — and whose state is a schema type migrated from the old build's descriptor to the new one's on every reload, an incompatible change refused with the field named and the old build left running. Measured against the Luau arm in the same window: C++ is **24× cheaper a call, 7× a property read and 14× an `on_tick`** (16 ns against 235 ns an instance, and engine code without the boundary another 8.7×); Luau is **three orders of magnitude faster from a saved edit to the new code** (1.5 ms against about 2.5 s, nearly all of it the compile, and 29 ms of the 35 ms swap an antivirus scan of the new library); on the seeded mistakes both catch **6 of the 7 shared ones before running**, a different six, and C++ adds lifetime, ABI, state-layout and hang mistakes of which two take the process down where Luau's sandbox cannot. **The recommendation above stands** — C++ for systems, Luau for content logic, declarative data for the bulk — and the write-up recommends **deciding the C# arm without building it**: it would land between the two arms on performance and iteration, and its one plausible margin, the error-rate proxy, is a row each arm can close in place (an enum accessor for Luau, generated field-path constants for C++ modules). Both decisions, G47 and G48 in the roadmap, are the owner's.

## 8.3 Graphics API

Verified facts as of September 2026:

- **Cluster acceleration structures.** Vulkan has only NVIDIA's `VK_NV_cluster_acceleration_structure` (driver 570+, RTX 20-series and later); no KHR or EXT version exists. AMD is pursuing a different approach (Dense Geometry Format via a provisional AMDX extension). D3D12 specifies cluster AS, cluster templates, and partitioned TLAS in the DXR Tier 2.0 draft (spec v0.38, September 2026), with a preview expected late 2026 and a stated goal of working on existing RT hardware via driver updates. Today, cluster AS on D3D12 is reachable only via NVAPI.
- **DXR 1.2** (opacity micromaps, shader execution reordering) is retail on D3D12 since Agility SDK 1.619 (February 2026). Vulkan has equivalents as EXT/NV extensions.
- **GPU decompression.** DirectStorage 1.4 (GDeflate and zstd) is cross-vendor on Windows. Vulkan's `VK_EXT_memory_decompression` is implemented by NVIDIA only so far.
- **Neural reconstruction.** DLSS 4.5 Ray Reconstruction via Streamline (MIT framework, proprietary DLLs) on all RTX GPUs; AMD FSR Ray Regeneration on RDNA4 only; nothing shipping from Intel.

**Recommendation: Vulkan as the primary API, Windows first, Linux second.** With Linux a stated target, mobile a nice-to-have, and a small team, one backend that covers all of them outweighs the D3D12 roadmap advantage. On the project's own development hardware (RTX 5090) cluster acceleration structures are available today through the NVIDIA Vulkan extension, so the cluster-RT path can be built and measured immediately. AMD and Intel use the fallback path until a cross-vendor route exists.

This is a close call, and an earlier draft of this plan went the other way on the strength of D3D12's cross-vendor cluster-AS roadmap. What tipped it: Linux as a real target, the effort budget, Vulkan's coverage of Android for a possible mobile tier, and the fact that the fallback path is needed regardless.

Costs accepted: cluster RT is NVIDIA-only on Vulkan for now; GPU decompression is NVIDIA-only on Vulkan (CPU decompression on efficiency cores otherwise); PIX is unavailable (Nsight Graphics and RenderDoc cover Vulkan on both platforms). Windows and Linux will not have identical feature sets where a vendor extension exists on one and not the other; the capability-tier system makes those gaps explicit rather than silent.

Keep the RHI thin and API-neutral, modeled on Vulkan 1.3/1.4 concepts that map cleanly to D3D12: dynamic rendering, synchronization2, buffer device address, descriptor indexing or descriptor buffers, indirect commands, timeline semaphores. Add a D3D12 backend when DXR Tier 2.0 cluster AS ships retail *and* AMD/Intel cluster RT matters for the target audience. Experiment **E2** spikes cluster AS on both APIs in the first month of Phase 1 so the cost of a D3D12 backend is known rather than guessed.

**Status, 2026-09-25: the RHI is API-neutral in its headers, not only in intent.** "Thin and API-neutral" had held for the concepts and not for the types: Vulkan types or includes were in 11 of `domain/gfx`'s 17 public headers, in 21 places of `systems/renderer`'s and in `foundation/window`'s, so every module that drew anything compiled against `vulkan_core.h`, and the leak grew with the renderer. As [10 §10.6](10-roadmap-risks.md#106-decisions-deliberately-deferred) decided, it is retired: public headers speak an engine vocabulary (`domain/gfx/rhi.h`'s handles, formats, usages, layouts and stages, `commands.h`'s `CommandList`, `resources.h`, `pipeline.h`), the renderer records through it and includes no Vulkan header at all, the Vulkan-facing headers are a named backend set (`domain/gfx/backend/vulkan/` and `foundation/window/backend/vulkan/`) included only by gfx, the window system and engine-view, and `tools/lint.ps1` refuses a regression ([gfx](../subsystems/gfx.md#the-rhi-surface-and-the-backend-surface)). No picture moved (222 captures and the reference corpus byte-identical) and no pass timing. **The D3D12 decision stays deferred on the trigger above**; what changed is its cost. A second backend now implements the functions the neutral headers declare — `CommandList`'s commands, buffers, images, uploads and one-shot submission, shader modules and the three pipeline kinds, device creation behind the same requirements table, the frame context, the render graph's barrier derivation and execution, the bindless set, capture, the GPU timers and the acceleration structure builds — plus a mapping file for the enumerations and a backend set of its own (a swapchain, and the window's glue for it); the renderer, both hosts and everything above them compile unchanged. What it cannot reuse is the cluster acceleration structure path, which has no retail D3D12 equivalent until DXR Tier 2.0.

## 8.4 Shaders

**Slang** (Khronos-hosted since November 2024, Apache-2.0 with LLVM exception, near-weekly releases): generics, interfaces, modules, reflection via C++ API and JSON, direct SPIR-V output, DXIL via DXC. Use Slang modules and link-time specialization instead of preprocessor permutations. Shader hot reload in the editor; offline compile and hash-keyed cache for shipping. The material graph compiles to Slang. Caveat: the C++ API is stable in practice but not formally frozen; pin versions.

**Status, 2026-12-11: variants are modules by define and constants, and a pipeline's cold time is the driver's, bounded by its module's size** ([the design](../experiments/pipelines-before-the-first-frame.md), [ADR-0087](../adr/0087-a-scenes-pipelines-are-made-before-its-first-frame.md), accepted 2026-12-14 as rewritten; roadmap R374, R398). "Link-time specialization instead of preprocessor permutations" is not what the tree does: the resolve's sixteen variants are wrapper files of `#define`s, and scene-wide switches are specialization constants folded by the driver. The cost that matters turned out to be the driver's compile from SPIR-V to a pipeline, not slangc's, and the driver digests the whole module it is handed whatever a constant folds away (a 0.14 MB pipeline from the 6.8 MB resolve module took 37 s cold). So the design takes the other way round: small modules by define for the resolve's pixel classes, constants for the switches inside them, and a scene's whole pipeline list, a function of what its content declares, compiled before its first frame and never during play. (2026-12-14: the owner allows compiling in play where it blocks no frame, and asks that a large world load and release pipelines as it streams; ADR-0087 is rewritten to that and accepted, so "never during play" holds for a scene that streams nothing and becomes "never on the frame's thread" for a world that does.) "A hash-keyed cache for shipping" stands for slangc's output; the driver's pipelines are kept per device and driver in the engine's own cache, by list.

## 8.5 Build system and CI

- **CMake + Ninja** with presets for MSVC and clang-cl; **vcpkg** manifest mode with a pinned baseline; **sccache** from day one; unity builds and precompiled headers for large modules.
- **One CPU baseline for the whole tree** ([ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md), [§8.9](#89-the-cpu-baseline-and-what-each-dependency-does-about-it)). `ENGINE_CPU_BASELINE` is `v3` (x86-64-v3: AVX2, FMA, BMI1/2, F16C, LZCNT, MOVBE) for every preset but `msvc-release-v2`, `linux-clang-debug-v2` and `linux-gcc-release-v2`, which are `v2` — a **test** baseline for the project's two pre-v3 GPU runners, not a second shipping tier. It is applied once, from the top-level directory scope, so the engine and every third-party library built here share it; a dependency that publishes an arch flag of its own follows it (Jolt) rather than arguing with it. AVX-512 is never a baseline and is reached only through runtime dispatch (§8.7 Stage 2, [11 §11.4](11-performance-principles.md#114-branch-free-hot-paths-and-constexpr-dispatch)).
- Single-command contract: `tools/dev build|test|bench|content|run` behaves identically for humans, agents, and CI.
- clang-format; clang-tidy with project checks; layer-dependency enforcement in the `engine_module()` CMake function; a license check driven by the dependency manifest and provenance metadata.
- **`tools/new-capability.ps1`** scaffolds a new capability — the module, the `engine_module(... OPTIONAL)` manifest and its `ENGINE_WITH_<NAME>` switch, the system skeleton with [ADR-0027](../adr/0027-additive-capabilities.md)'s registration points as a checklist in the header, tests, a size table, an optional schema and bench, the `docs/subsystems` page and its README row, the module's name in the root README's layout row for its layer (which the documentation check holds to the declared modules, roadmap T251), and the `add_subdirectory` line — so that adding a capability is additive by construction ([02 §2.8](02-architecture.md#28-adding-a-capability)). It refuses to overwrite anything, and **its output is `clang-format` clean for a capability of any name**: every comment line and every include in the templates is interpolated with the name, so a line that fits for `cloth` overruns the column limit for `deformable_volume_field` and clang-format reflows it into the rest of its paragraph, and which include group the capability's own header belongs to depends on its layer. Both are computed rather than written out (`Split-LongCommentLine`, `Format-IncludeBlock`), because the first thing a new owner sees must not be a diff they did not write. `tools/new-capability.Tests.ps1` scaffolds into a temporary directory and checks the result — including running clang-format over every generated file with a short name, a long one and a `core`-layer capability, and asserting it changes nothing; it names the binary and version it used, and skips those checks with a note where clang-format is absent or older than 10 (which is where `--dry-run` arrived) rather than failing. No version is pinned: 19.1.5, 22.1.3 and — since the local Linux container carries Ubuntu 24.04's — 18.1.3 were all measured against this scaffold's output and agree. **The verdict is `--dry-run --Werror`'s exit code, never a comparison of clang-format's stdout with the file's text** — PowerShell decodes a native process's stdout with the console's active code page, and these templates are full of em dashes and section signs, so a text round trip reports every generated file as differing on any console that is not UTF-8, which is the Windows default and what CTest gives you. It runs under CTest as `tools.new_capability`.
- **The minimal configuration.** `ENGINE_MINIMAL=ON` (the `msvc-minimal` and `linux-clang-minimal` presets) turns every optional capability off at once; the disabled modules disappear from `modules.json` and are listed there under `disabled_capabilities`. CI builds and tests it, which is the proof that nothing in the tree depends on a capability ([11 §11.10](11-performance-principles.md#1110-absent-capabilities-are-free)).
- **The capability graph.** `engine_capability_requires(<capability> <other>...)`, at the top of a capability's `CMakeLists.txt`, says that this capability cannot be built without another one — the case [ADR-0027](../adr/0027-additive-capabilities.md)'s "revisit when" anticipated and `systems/animation` was the first to hit, because a capability that *ticks* links `domain/ecs`, which is itself optional. A capability with an unsatisfied requirement resolves **off**, says so once on the configure's status line, and is listed in `modules.json` under `disabled_capabilities` like any other. It never switches the required capability *on*: `ENGINE_MINIMAL=ON` has to mean what it says. Without the edge, `engine_module()` still refuses the dependency outright, which is the right answer for a non-capability module and now names the function in its error.

  **The graph has a build of its own**, because neither of the two it had exercised it: `msvc-no-ecs` and `linux-clang-no-ecs` are everything on except `ENGINE_WITH_ECS`, so `systems/animation` has to follow `domain/ecs` off through its declared edge and the rest of the tree has to build and pass without either. All-on never consults the graph and all-off switches everything off for a different reason, so a capability that links another and forgot to declare the edge passes both and fails only here. CI runs the Linux one beside `linux-clang-minimal`. *2026-09-27 ([ADR-0046](../adr/0046-scene-generators-register-themselves.md)):* `engine_module()` now refuses both in **every** configuration — a module that is not a capability listing one among its dependencies (the conditional link [ADR-0037](../adr/0037-scene-reader-links-ruins-where-configured.md) allowed the renderer once, and the dunes took a second time into the renderer and the world, both gone with the scene-generator registry), and a capability listing another it has not declared with `engine_capability_requires` (capability names compared as their switches are, whatever their case). The forgotten edge fails at the first configure of any preset; the no-ecs presets stay, as the builds that prove a declared edge switches its capability off and the rest still passes. Hosts (`engine_app`) and test targets link capabilities as before.
- **Generators are tagged, and `modules.json` says which** (2026-11-09, roadmap T79, [ADR-0060](../adr/0060-generators-stay-in-domain-tagged.md) proposed). `engine_module(... OPTIONAL WHOLE_ARCHIVE GENERATOR <kind>:<name>...)` marks a capability the hosts link for its registrars, with the registrations it makes; the hosts that read a scene link every tagged module through `engine_host_generators()` (`cmake/EngineGenerators.cmake`), and the configure stops when they differ ([scene_gen](../subsystems/scene_gen.md#which-generators-a-host-carries)). `modules.json` gained three things and lost none: a tagged module's row carries `"generator": ["mesh:rock", ...]`, the file carries the configuration's list by name (`"generators": [...]`, empty under `ENGINE_MINIMAL`) and each host's written exclusions (`"generator_hosts": {"engine_view": {"excludes": {}}, ...}`). The modules and their edges are what they were; a host's generator edges are listed by name.
- **Status, 2026-09-19: the Linux gate runs locally.** `tools/linux-build.ps1` builds and tests the four Linux presets in a container built from `tools/ci/linux.Dockerfile` — Ubuntu 24.04 (what `ubuntu-latest` is), the apt list `ci.yml` installs, CMake 3.28, Clang 18, GCC 13, PowerShell 7 — on the Windows development desktop, in about eight minutes warm and nineteen cold. The reason it exists is written down in [local Linux builds](../ci/local-linux.md): hosted CI refused every job for about a day in September 2026, roughly a hundred commits landed that no Linux compiler had seen, and **five real defects** came out of the first four runs — four of them warnings MSVC has no equivalent for, and one a determinism test comparing two bytes of struct padding that the allocator had been zeroing by luck. A gate that exists only on somebody else's machine is a gate that can be taken away; this one costs a command. It does not replace `ci.yml` and it draws no pictures — the GPU half is still [the two self-hosted machines](../ci/self-hosted-runners.md).
- Tooling scripts are written for PowerShell 7 (`pwsh`, cross-platform) or built as small C++ tools by CMake, not Python, so the repo has no toolchain dependency beyond Visual Studio or Clang.
- CI: Windows GPU runners (NVIDIA and AMD); nightly extreme-resolution and reference-image jobs; replay determinism; migration corpus; sanitizer builds.
- Bazel/Buck2 were considered for hermeticity and remote caching and rejected for now because of Windows and graphics-SDK friction. Revisit if build time dominates agent iteration.

## 8.6 Dependency candidates

| Area | Library | License | Notes |
|---|---|---|---|
| Windowing, input | SDL3 (3.4.x) | zlib | |
| GPU memory, loader | Vulkan Memory Allocator 3.4; volk | MIT | D3D12MA if a D3D12 backend is added |
| Shaders | Slang (2026.x) | Apache-2.0 + LLVM exception | |
| Mesh processing | meshoptimizer 1.2 | MIT | Includes `clusterlod.h` DAG builder |
| UV charting and packing | xatlas (pinned commit) | MIT, with BSD-3 OpenNL inside | The content build's `--atlas repack` ([atlas](../subsystems/atlas.md)); build machines only |
| Graph partitioning | METIS 5.2.1 | Apache-2.0 | Low activity since 2022; meshoptimizer's builder may suffice |
| Cluster LOD + cluster AS reference | nvpro `vk_lod_clusters`; RTXMG SDK 2.0 | Apache-2.0; NVIDIA RTX SDKs License | Reading material, not linked |
| ReSTIR | RTXDI 3.1 | **NVIDIA RTX SDKs License** | Proprietary: fine in a shipped game, not redistributable in an open engine. Treat as reference |
| Denoising | NRD 4.x | **NVIDIA RTX SDKs License** | Same caveat. OIDN 2.5 (Apache-2.0) for the reference path |
| Upscaling | Streamline 2.14 (MIT) + DLSS DLLs (RTX SDKs License); FSR SDK 2.3 (MIT + DLL EULA); XeSS | Mixed | |
| Image metric | FLIP 1.7 | BSD-3 | |
| Physics | Jolt 5.6 | MIT | Optional cross-platform determinism at ~8% cost |
| Navigation | Recast/Detour (main; last tag 1.6, 2023) | zlib | Tile-cache rebuild ~2 ms per tile in 2011 numbers; re-measure (E11) |
| ECS | flecs 4.1 | MIT | Evaluate (E6) |
| Persistence | SQLite | Public domain | |
| Allocator | mimalloc 3.x | MIT | |
| Profiling | Tracy 0.14 | BSD-3 | |
| Tools UI | Dear ImGui | MIT | |
| Game UI (candidate) | RmlUi 6.3 | MIT | HTML/CSS-like; decision deferred |
| Scripting (candidate) | Luau | MIT | 0.739 in `foundation/scripting`, the E7 Luau arm (§8.2 status note); the VM and compiler only, the type checker in tests |
| SIMD kernels | ISPC 1.31 | BSD-3 | Multi-target dispatch |
| CPU ray tracing (offline, tools) | Embree 4.4 | Apache-2.0 | Baking, validation, AI line-of-sight |
| Textures | KTX-Software/Basis; bc7enc | Apache-2.0; MIT | |
| I/O | Platform async I/O (IOCP, io_uring); `VK_EXT_memory_decompression` | n/a | DirectStorage only with a future D3D12 backend |
| Compression | zstd; meshoptimizer codecs | BSD; MIT | |
| Hashing | BLAKE3 or xxHash | CC0/Apache-2.0; BSD-2 | |
| JSON | simdjson (read); yyjson (write) | Apache-2.0; MIT | |
| glTF | fastgltf or cgltf | MIT | |
| USD interop | LightUSD 1.0-rc (formerly tinyusdz) | Apache-2.0 | Dependency-free; full OpenUSD 26.x not needed |
| Audio | miniaudio; Steam Audio 4.8 | MIT or public domain; Apache-2.0 | |
| Local LLM (Tier ≥ 1) | llama.cpp | MIT | |
| Testing | Catch2 or doctest | BSL-1.0; MIT | |
| Logging, formatting | fmt; spdlog | MIT | |

**Deliberately no external dependency**: render graph, cluster runtime pipeline, software rasterizer, job system, tunables and calibration, document model, transaction system, protocol code generation, sim scheduler, event log, LOD framework, support graphs.

Every entry above is compatible with the engine license policy in §8.8. The proprietary rows (RTXDI, NRD, DLSS/FSR DLLs) are listed as reading material or optional plugins, never as engine dependencies.

## 8.7 Hardware characterization, scaled to fit

**Stage 1 (Phase 0): detection, no benchmarking.** CPUID and `GetLogicalProcessorInformationEx` for cores, caches, cache domains (CCDs), and hybrid core classes; D3D12 feature and memory queries for the GPU. A topology-aware job system: worker pools per cache domain; a performance-core pool for sim and render; an efficiency-core pool for streaming, decompression, and inference; work stealing prefers the same domain.

**Stage 2 (Phase 1): tunables.** Every kernel registers parameters (batch size, prefetch distance, workgroup size, variant enum) with defaults, ranges, and a benchmark harness function. ISPC multi-target covers SIMD width. Parameters are read once outside hot loops; compile-time variants exist only where the inner loop's code shape changes.

**Stage 3 (only with evidence): calibration runner.** Runs registered harnesses on real engine data; stores a profile keyed by hash(CPU ID + microcode, memory configuration, GPU ID + driver, OS, engine version); adopts a non-default value only on a statistically significant gain of at least 5%; a regression guard reverts to defaults; optional low-frequency recalibration during load screens.

Trigger for Stage 3: two owned machines disagree on the best value of any tunable by more than 10% of frame time (experiment **E3**).

The intent behind hardware characterization in the brief was chiefly thread pinning and cache-domain/NUMA locality. That is all in Stage 1 and happens on day one without any benchmarking; the coding standards it implies are in [11 §11.5](11-performance-principles.md#115-threads-cores-and-memory-locality).

## 8.8 Engine license and dependency policy

**Decision: Apache-2.0.** Games built on the engine owe nothing but attribution and may be closed source; redistributors of the engine itself also preserve the NOTICE file. Apache-2.0 was chosen over MIT for its explicit patent grant, which matters for a graphics engine. Not GPL under any circumstances.

Dependency policy that follows from it:

| Dependency license | Policy |
|---|---|
| MIT, BSD, zlib, Apache-2.0, BSL-1.0, public domain | Allowed; vendored or via vcpkg |
| LGPL | Allowed only as a dynamically linked, user-replaceable library, and avoided where a permissive alternative exists |
| GPL, AGPL, SSPL, and other copyleft or source-available licenses | Not allowed |
| Proprietary SDKs (NVIDIA RTX SDKs License, DLSS/FSR/XeSS binaries, DirectStorage) | Never in the engine repository or binary. Exposed as **optional plugin modules** behind a stable interface; the game developer fetches the SDK and accepts its license. The engine is fully functional without them |
| Model weights | Only licenses permitting redistribution and commercial use; conditions reviewed individually ([12-ai-usage-policy](12-ai-usage-policy.md)) |

Consequences already reflected in this plan: ReSTIR and a baseline denoiser are implemented in-house; vendor upscalers and neural denoisers are plugins; every dependency in §8.6 is permissive. A license check runs in CI against the vcpkg manifest, the plugin manifests, and the provenance metadata of every asset.
## 8.9 The CPU baseline, and what each dependency does about it

[ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md) sets the promised minimum CPU to **x86-64-v3** (AVX2, FMA, BMI1/2, F16C, LZCNT, MOVBE; Haswell 2013 and Zen and newer, 4 cores / 8 threads) with AVX-512 dispatch-only, and keeps **x86-64-v2** as a test baseline for the two GPU runners that are older than that ([self-hosted runners](../ci/self-hosted-runners.md)). `cmake/EngineCpuBaseline.cmake` puts the flag on the top-level directory before anything is fetched or added, so it reaches every target in the tree at once: `/arch:AVX2` on MSVC and clang-cl, `-march=x86-64-v3` on GCC and Clang, and nothing at all for `v2` on MSVC, where the x64 default's SSE2 plus explicit SSE4.2 intrinsics is what that baseline already means.

**Status, 2026-10-07: one owned machine is an AVX-512 part.** [ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md) closes its consequences for plan 11 with "none of the owned machines is an AVX-512 part today", and the development desktop is one: the i9-10980XE (18 cores, 36 threads) its own experiment and most of the measurements since ran on reports AVX-512F, BW and VL (read back on 2026-10-07 through .NET's intrinsics on that machine), and [remote Linux builds](../ci/remote-linux.md) records the same CPU as "AVX2 and AVX-512" on 2026-09-22. ADR-0031 is accepted and stays as it was written; the sentence was true of the two GPU runners and not of the desktop. What it decides does not move: AVX-512 is still never a baseline, no target is compiled with it, and a kernel that wants it selects it at run time from `platform::cpu_features()`. What changes is the practical half of the sentence: an AVX-512 variant, if one is ever written, can be run and measured on the owner's desktop, and the two v2 GPU runners, which have none, are the machines its fallback path runs on.

Applying it in one place is only half the job: a dependency with an instruction-set opinion of its own has to be made to agree, and a dependency with **runtime dispatch** has to be understood rather than configured. What each one here does, read from the pinned source at the versions `cmake/Engine*.cmake` fetch:

| Dependency | Arch options of its own | What it does about the ISA | What we do |
|---|---|---|---|
| **Jolt** 5.6 | `USE_AVX`, `USE_AVX2`, `USE_AVX512`, `USE_SSE4_1/2`, `USE_LZCNT`, `USE_TZCNT`, `USE_F16C`, `USE_FMADD` | Puts the arch flag on the `Jolt` target as **PUBLIC**, so it reaches every target that links physics, and its headers change shape with the matching `JPH_USE_*` defines | The options follow `ENGINE_CPU_BASELINE` (`cmake/EnginePhysics.cmake`). `USE_AVX512` stays off (dispatch-only, and Jolt has no dispatch); `USE_FMADD` stays off at every baseline because `CROSS_PLATFORM_DETERMINISTIC` ignores it anyway |
| **meshoptimizer** 1.2 | none | **Runtime dispatch, conditionally.** `vertexcodec.cpp` compiles an SSSE3+POPCNT path with a `cpuid` fallback when the compiler was not told it has SSSE3, and drops the fallback when it was. Everything else in the library is scalar | Nothing to set. Under v3 the `cpuid` check disappears and the SSSE3 path becomes unconditional, which is correct because v3 contains SSSE3 |
| **SDL3** 3.4 | `SDL_ASSEMBLY`, `SDL_SSE*`, `SDL_AVX`, `SDL_AVX2`, `SDL_AVX512F` | **Runtime dispatch.** The options only decide whether a path is *compiled*; each is reached through `SDL_HasAVX2()` and friends, and the per-function targeting attributes keep the flags off the target | Nothing to set. SDL runs correctly at either baseline |
| **Tracy** 0.14 | `NO_ISA_EXTENSIONS` (in `cmake/config.cmake`) | `config.cmake` does `add_compile_options(/arch:AVX2)` and `-march=native` — but only the **server-side** tools include it (`profiler/`, `capture/`, `import/`, …), and this tree builds the client library alone | Nothing to set, and nothing to fear: the client's own `CMakeLists.txt` never includes that file. Worth re-checking on a version bump |
| **flecs** 4.1 | none | Plain C, no intrinsics anywhere in `src/` or `include/` | Nothing |
| **SQLite** 3.53 | none | Plain C amalgamation, no intrinsics | Nothing |
| **Recast/Detour** 1.6 | none | Plain C++, no intrinsics | Nothing |
| **xatlas** (pinned commit) | none (`XA_MULTITHREADED`, `XA_DEBUG` and friends are not ISA options) | Plain scalar C++, no intrinsics anywhere in `xatlas.cpp` | Nothing for the ISA: compiled by `cmake/EngineAtlas.cmake` in the top-level scope, so it carries the baseline flag like the engine. `XA_MULTITHREADED=0` is set for a different reason — its own scheduler starts a thread per CPU per atlas, whatever the caller's budget ([atlas](../subsystems/atlas.md)) |
| **stb_image** (pinned commit) | none | `STBI_SSE2` is defined unconditionally on x86-64 (where SSE2 is guaranteed) and `stbi__sse2_available()` is a compile-time `1` there; the NEON paths are the other branch | Nothing. Compiled into `foundation/image`'s own translation unit, so it follows the tree's baseline |
| **Luau** 0.739 | none that the VM, the compiler or the analyser use (`LUAU_*` build options are about CLI tools, tests and linkage) | **Runtime dispatch, conditionally**, like meshoptimizer: the fast paths of `math.floor`, `math.ceil` and `math.round` use SSE4.1's `ROUNDSD` behind a `cpuid` check when the compiler was not told it has SSE4.1 or AVX (`luaconf.h`), and unconditionally when it was. The native code generator, the one part with an instruction-set opinion, is not built | Nothing to set. At v3 the check disappears; at v2 it selects `ROUNDSD` on both runners, which have SSE4.1. Compiled in the top-level scope, so it carries the baseline and `-ffp-contract=off` like the engine ([scripting](../subsystems/scripting.md)) |
| **Vulkan-Headers, volk, VMA, cgltf, doctest** | none | Headers only | Nothing |
| **Slang** | n/a | A downloaded compiler binary, not built here | Nothing |

Two things follow that are easy to get backwards. A dependency with **runtime dispatch** is not a dependency that needs a baseline — raising ours changes what it selects, not whether it works — so meshoptimizer and SDL need no option and no watching beyond a version bump. A dependency that publishes a **PUBLIC** arch flag is the opposite: it sets the baseline for everything downstream of it, which is how Jolt's default came to be the thing that decided the whole tree's instruction set for a year. The rule that comes out of it: **a dependency never gets to choose the baseline; it is told.**

**Status (host tools, 2026-09-22).** The baseline reaches every target that ships — and, until [ADR-0034](../adr/0034-host-tools-build-for-the-build-machine.md), it also reached the one executable the build runs on the build machine, `tools/schemac`, which is how a v3 build on the Sandy Bridge GPU server died six minutes in with SIGILL and nothing printed. A host tool now compiles for the compiler's default (`engine_host_tool()`), a v3 build on a v2 machine builds to the end and fails only at the first engine binary it runs, with ADR-0031's one line, and `build.cpu_baseline` reads `compile_commands.json` and `build.ninja` after every build to check the classification: host tools and `core/platform` carry no instruction-set flag, everything else carries all of the baseline's, and nothing the build runs is anything but a declared host tool. The configure-time refusal that stood in for this (`ENGINE_ALLOW_UNRUNNABLE_BASELINE`) is gone.

**Status (floating-point contraction, 2026-09-24).** The baseline has a consequence besides which instructions exist: at v3 GCC and Clang fuse `a*b + c` into one FMA of their own accord, MSVC's `/fp:precise` never does, and a v2 build cannot. That made the content build's output a function of the compiler — meshoptimizer's clusterizer and simplifier built a different LOD DAG under GCC and Clang at v3 than under MSVC from the same bytes — so every target, third-party ones included, is now compiled with `-ffp-contract=off` from `cmake/EngineFpContraction.cmake`, added beside the baseline flag and for the same reason ([ADR-0035](../adr/0035-no-floating-point-contraction.md)). It is tree-wide because a per-dependency flag was measured to leak: header-only code the compiler does not inline is a weak copy in every object, and the linker picks one. The table above needs no column for it: no dependency here sets contraction of its own except Jolt, whose `CROSS_PLATFORM_DETERMINISTIC` already asked for the same thing.

