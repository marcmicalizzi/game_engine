# Agent-Native High-Performance Game Engine

An engine built from first principles around four priorities: rendering efficiency and fidelity (cluster geometry, hybrid ray tracing, extreme resolutions), hardware-aware execution, agent-native development tooling where every developer operation is a structured API, and persistent, systemic, physically reactive worlds.

**Status** lives where it is kept current, not here: [docs/roadmap.md](docs/roadmap.md) is the live board of every development item — done and with what, in progress, open, blocked or deferred, what each waits on, and what it would take — and the phase ledger in [docs/plan/10-roadmap-risks.md §10.8](docs/plan/10-roadmap-risks.md#108-calibrating-the-estimates) records each phase's estimate, actual and exit criteria as they are met, and every plan page carries dated status notes beside the intent it reports on. In one line as of 2026-11-30: Phase 0 (foundations) closed on 2026-09-15, and Phase 3's exit was met on 2026-09-25, a tile-streamed world with 10^5 scheduled NPCs that saves, loads and replays to one persistent-state hash on every compiler; Phase 1 (renderer core) is built and its exit waits on one clause, the nightly reference comparison, which needs a runner with ray tracing hardware; work from Phases 2, 4 and 5 stands beside them with none of their exits recorded yet ([10 §10.2](docs/plan/10-roadmap-risks.md)).

What that is today, each piece with a page in the [subsystem index](docs/subsystems/README.md):

- **The renderer**: cluster geometry with a LOD DAG, GPU culling and two-pass occlusion; a 64-bit visibility buffer written by mesh-shader, vertex-pipeline and software rasterizers and by a ray path held to the same picture; a material resolve with ray-traced shadows or cascaded maps, a traced bounce and reflections; a sky by place and date; water surfaces, streams and a shallow-water step on the GPU; a wind field among obstacles and trees that move in it; a grass sward; volumetric dust, cloud and fire; geometry streaming; world positions in f64 that no shader ever holds; a GPU path tracer as the reference; and frame budgets flown along camera paths at every merge.
- **The world**: tile streaming, an ECS under the engine's own scheduler, a persistent store, physics, navigation, collision and a walking player, scheduled NPCs, save, load and deterministic replay, and sound synthesised from the world's state.
- **Content**: glTF import, the content build and its content-addressed derived-data cache, block-compressed textures, generated material sets, and procedural solvers for the ground and what stands on it — eroded landforms, channels, caves, rocks, trees, ground cover, footpaths and bridges, dry-stone walls, dwellings, a village, ruins, a city — and the character standard's first data, with tissue and muscle models.
- **The agent-native half**: every operation a schema-typed protocol method, with roles, leases and proposal layers; a command-line client, a Luau console and an MCP bridge over it; a structural merge for authored layers; and an editor whose review queue is closed by a person.
- **Games**: hot-reloadable C++ game modules, an exported SDK, a repository template, and a packaging tool for a build a tester double-clicks.

Where things are written down:

- **Plan**: [docs/plan/README.md](docs/plan/README.md) is the technical plan and the source of intent.
- **Decisions**: [docs/adr/README.md](docs/adr/README.md) indexes the architecture decision records.
- **Modules**: [docs/subsystems/README.md](docs/subsystems/README.md) has one page per module — purpose, owned data, invariants, public API, how to test.
- **Measurements**: [docs/experiments/README.md](docs/experiments/README.md) holds the numbers the decisions rest on.
- **Working in this repo**: [AGENTS.md](AGENTS.md) covers build, test, layering and conventions for humans and agents alike. It is the entry point every session reads first.
- **Contributing**: [CONTRIBUTING.md](CONTRIBUTING.md) says what a pull request carries so its value can be judged before its diff is read: the problem with a number, the change, the numbers after, what it reaches, what a check refused, what changed in behavior, what was run.
- **Writing a game on it**: [docs/game-authoring.md](docs/game-authoring.md) is the author's guide — a game module, the exported SDK, the repository template, packaging a build for a tester — for a game in a repository of its own.

## Layout

Source is one directory per module, layered lowest to highest, and CMake refuses a dependency that points up:

| Directory | Layer | Holds |
|---|---|---|
| `core/` | L0 | `base`, `platform`, `memory`, `containers`, `math`, `jobs`, `log`, `profiling`, `schema` (the schema runtime), `json`, `hash`, `time`, `ids` |
| `foundation/` | L1 | `io`, `net` (loopback only), `window`, `input`, `image`, `store`, `scripting`, `hotload`, `webview`, `tunables`, `bench`, `profiler`, `gpu_lock`, `content_class` |
| `domain/` | L2 | `gfx` (RHI and render graph), `geometry`, `texture`, `materials`, `matgen`, `assets`, `atlas`, `content_build`; `doc`, `protocol`, `ecs`, `sim`, `events`, `economy`, `contacts`; `physics`, `nav`, `anim`, `audio`, `tissue`, `fracture`, `support`; `sky`, `terrain`, `tileset`, `water_state`, `wind_field`, `mesh_ground`; `placement_check`; and the world's solvers and generators with `scene_gen`, their registry: `landform`, `channels`, `caves`, `rocks`, `soil`, `litter`, `deadwood` (and `deadwood_schemas`, its schema types), `wetland`, `flora`, `cover`, `routes`, `bridges`, `walls`, `structures`, `dwellings`, `village`, `ruins`, `city`, `authored`, `perception` |
| `systems/` | L3 | `renderer`, `world`, `doc_scene`, `scatter`, `water`, `water_live`, `volumetrics`, `animation`, `kinematics`, `bodies`, `muscle`, `muscle_sim`, `npc`, `scene_collision`, `audio_system`, `world_sound`, `particles`, `precipitation` |
| `apps/` | L4 | the executables below, and `engine_shell`, the browser shell `engine-host --listen` serves |
| `game/` | L5 | per-game code, as hot-reloadable game modules ([hotload](docs/subsystems/hotload.md)), fixtures only: `game/sandbox_npc` is E7's and `game/walk_poc` the game runner's; a real game lives in a repository of its own |

The documentation check holds this table to the tree: every module an `engine_module()` declares is named, in code, in its directory's row, and nothing that is gone ([structure and citations](docs/ci/structure-and-citations.md#the-root-readme-held-to-the-tree)). The [subsystem index](docs/subsystems/README.md) has a page for each, and `build/<preset>/modules.json` is the module graph after a configure.

The executables build into `build/<preset>/bin/`: `engine-host` (the engine as a JSON-RPC 2.0 server, over stdio or a loopback WebSocket that also serves the browser shell), `engine-cli` (its command-line client, and the runner of Luau console scripts), `engine-view` (renders a mesh, a scene or a streamed world to a window or a PNG, flies camera paths, benchmarks, walks a scene interactively and runs a game module), `engine-editor` (one window: the web shell beside a live Vulkan viewport, both clients of the editor's own listener; picking, a gizmo, edits as commands through the protocol's session, and the review queue), `engine-content` (the content build: glTF to `.clusters`, images to block-compressed `.tex`, the derived-data cache, the generators' commands, generated material sets, tissue definitions), `engine-image` (image decode and encode checks), `engine-input` (the input-device probe), and `engine-mcp` (the MCP bridge: a Model Context Protocol server for agents' clients, over an engine-host of its own or attached to a running editor or host). `docs/subsystems/apps.md` documents each.

`schemas/` is the IDL source of truth, `tools/` holds the PowerShell 7 scripts and small C++ tools that drive everything, `content/` holds test scenes, golden images, frame budgets and recorded input, `templates/` holds the game repository template, `tests/` holds the support code every test target shares, and `third_party/` holds vendored dependencies under permissive licenses only.

## Build

Requirements: Visual Studio 2026 with the C++ workload (bundled CMake and Ninja are used automatically), PowerShell 7. On Linux: Clang 18+ or GCC 13+, CMake 3.28+, Ninja. Every preset compiles for x86-64-v3 (AVX2; Haswell, Zen and newer) except the `-v2` and `linux-server` presets, which exist for the two older GPU test machines. Anything that draws needs a GPU with a Vulkan 1.3 driver; mesh shaders and ray tracing are used where the device has them, and a card with neither draws the same clusters through the vertex pipeline with cascaded shadow maps.

```powershell
tools/dev.ps1 configure
tools/dev.ps1 build
tools/dev.ps1 test
```

`tools/dev.ps1 test -Affected` runs only what a change can reach, which is what a branch runs before it is handed over, and `-NoDriver` runs on a machine with no GPU. `tools/dev.ps1 lint` and `tools/dev.ps1 docs` run the checked rules; `tools/linux-build.ps1` runs the Linux presets in a container on the same machine. A fresh checkout has no material sets and no sample models: `engine-content matgen` builds the engine's own generated sets and `tools/fetch-samples.ps1` downloads a pinned, license-checked set of glTF models, each into a folder git ignores. AGENTS.md has the rest.

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Games built with the engine owe attribution only. The engine's own reference games are licensed apart from it, in repositories of their own: Desert Survival's code under GPL-3.0 with non-commercial assets and a trademarked title, so that it stays readable and buildable as the reference implementation while a low-effort clone cannot be sold ([ADR-0047](docs/adr/0047-reference-games-are-licensed-apart-from-the-engine.md), proposed); Island City is an engine demo under the engine's terms unless it becomes a game.
