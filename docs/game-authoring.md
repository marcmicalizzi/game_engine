# Writing a game on the engine

This is the author's guide: for someone who has never opened the engine's tree, and may be a model
writing C++ from the headers. It says what a game module is, how the loop of building and running
one goes, what the exported SDK and the repository template give you, the rules a module has to
keep so that a run replays, how to package a build for a tester and read what comes back, and what
is not there yet. It does **not** restate the contract — the fields a module reads and the services
it may call change with the engine, and one page is kept current:
[apps.md, "The game contract"](subsystems/apps.md#the-game-contract). Read this page once, that
section every time the engine moves. Roadmap P42 made the kit; P41 made the runner it drives.

## What a game module is

**One shared library the engine loads into its walking session.** `engine-view --game <module.dll>`
loads it before any window, ticks it 240 times a second from the walking session, draws the HUD it
asks for, watches its file and swaps a rebuild in while the session runs, ends the run when the
module says so, and writes a report at exit ([apps.md, "--game"](subsystems/apps.md#--game-running-a-game-module)).
The module is three things:

- **One struct of state**, declared in a `.schema` file beside the code (`struct Run @version(1) { seconds: f64 = 0 ... }`),
  of fixed-layout values only — numbers, bools, the fixed vector types, nested structs of the same;
  never a string, an array or a pointer ([hotload.md, "What a module's state may hold"](subsystems/hotload.md#what-a-modules-state-may-hold)).
  The host allocates one object of it when the module loads, carries it across every rebuild through
  the old and the new build's descriptors (a field added starts at its default, one removed is
  dropped), and `--game-state <file>` saves and restores it. Nothing else the module keeps survives a
  rebuild, so everything that matters is in the state.
- **`on_load`**, called when the module is loaded and after every rebuild: it resolves, by name, the
  fields of the tick it will read (`resolve(context, "engine.game.GameTick", "dt", field)`) and
  declares the game actions it listens to (`game_action(context, "interact", bit)`). A name that
  does not resolve refuses the load, naming it, and the old build keeps running — which is how an
  engine-side rename reaches a game: loudly, never as a wrong read.
- **`game_tick`**, exported as a `TickFn`, called every tick with a view of that tick: it reads the
  fields it resolved (`read`), changes its own state, says what the HUD shows (`hud_text`,
  `hud_meter`), and may end the run (`end_run`) or ask the world a question (`nearest_placement`).

Everything the module knows about the world comes through that view and those services; everything
it keeps is its state. It links no engine library: its include path is the engine's core headers
and `foundation/hotload/module_abi.h` (the contract's source) and `module_state.h`, and it is
compiled with the engine's own flags. [`game/walk_poc`](../game/walk_poc/walk_poc.cpp) is the
engine's fixture — thirst, water at the ruins, a day counter — and `templates/game-repo/src/` the
smaller module the template starts from; both are the contract in use.

## The loop

Build the module, run it, edit, rebuild while it runs. From a game repository made by the template:

```powershell
./build.ps1                                # src/*.cpp and *.schema -> build/<name>.dll
./run.ps1 -Report report.json              # a window on the desert, the module loaded; Escape twice ends
./build.ps1                                # in another shell, while the window is open: the running
                                           # session swaps the new build in on its next frame
./run.ps1 -EngineArgs "--game-state save.json"   # save the state at exit, restore it next time
./run.ps1 -Offscreen -Frames 60 -Report report.json   # no window: the SDK's recorded walk, the same ticks every time
```

`run.ps1` passes `--walk --game`, and `--world` where the scene streams one; the keys are
engine-view's map (W A S D walk, Shift sprints, the mouse looks, Space jumps, E `interact`, Q `use`,
1–4 `game_1`..`game_4`, `[` `]` the day longer or shorter, `,` `.` the world slower or faster, Escape gives the mouse back and ends).
A rebuild the host refuses — another ABI, a state type with an owning field, a name that no longer
resolves — says why once on stderr and keeps the old build running. `-Offscreen` replays
`content/sessions/walk-synthetic.jsonl` from the SDK (two seconds of walking with E pressed once,
at 240 Hz) with no window and writes the same report; because a `--game` session is a function of
its ticks, the module's state at the end is a function of the module alone, which is how a module
is tested and what the engine's own test of the kit does.

## The SDK: a folder, three commands

The engine side of a game repository is **one folder the author copies**, written by
`tools/export-game-sdk.ps1 -Preset msvc-release -Out <dir> [-Zip <file>] [-Force]` from a built preset
of the engine's tree. An `-Out` that is not there or is empty is written; one that is not empty is
refused unless `-Force` is given **and the folder is an export**, and then **all that is in it is
removed** and the SDK written anew (T481).

**What makes a folder an export is its mark**, the plain file `.engine-sdk-export` at its top: three
lines that say what the file is for, with no path, name or date in them. It is the first thing the
exporter writes there and the last thing it removes, so an export that stopped part way, or a removal
that did (a file in use), still carries it and the next `-Force` replaces it; `sdk.json` is the first
thing removed, so neither is taken for an SDK in the meantime. Its name is what counts and not its words:
an empty file of that name is a mark, since an export can stop while it writes one. A link inside the
folder goes as a link, and what it leads to is not touched. A folder that is not
empty and has no mark, or whose mark is a link or a folder, is refused with `-Force` as without,
nothing in it touched, and no flag overrides that: another checkout, a game's folder, a drive's root.
**A finished SDK keeps its mark**, in the folder and so in the zip of it, because an SDK at a fixed
path is moved to a newer engine by exporting onto it again, and nothing else tells a finished one from
any other folder (`sdk.json` does not: it is written near the end). So what an author adds to an SDK's
folder goes with the next `-Force`, a `.git` it was given too; to keep it, delete the mark, or keep it
elsewhere. A marked folder with a name at its top that ends in a dot or a space, which Windows takes for
another, is refused before anything goes, and so is a `-Force` run from inside the folder it would empty
(the session's location or the process's directory, by a link too): run it from outside. A link in that
folder that leads out of it is a place inside it on Windows, where a process keeps the link's name, and a
place outside it on Linux, where a process stands where the link leads and is not refused. An SDK exported
before 2026-12-25 has no mark: remove it by hand once, or export beside it.

The first thing the exporter does, with `-Force` or without and whatever mark is there, is to refuse an
`-Out` that is its repository, holds it or is inside it, naming the path, the repository and which of
the three it is (a folder holding the checkout was not refused, and `-Force` would have removed the
checkout with it). The comparison is name by name and
not by how the text begins, so a folder `repo2` beside `repo` is free; it takes a relative path from
the caller's folder, ignores case on Windows, follows links on either side and a drive made with
`New-PSDrive`, and refuses a path whose links it cannot follow, one with a stream's colon in a name, and
one that begins with `\\?\` and has a name ending in a dot or a space, which is another folder without
that beginning. It
does not see through a drive letter made with `subst`, a volume mounted on a folder or a share of the
machine's own disks: give `-Out` by its drive. It knows one checkout, the one its script is in; what
keeps another one, or this one by a name it does not see through, is that neither has a mark.

**`-Zip` names a file that ends in `.zip`, and replaces one already there only with `-Force`** (T488). Until
2026-12-25 it replaced whatever file it was given, so a mistyped path lost one. It is held to the
comparison above, and refused where it is the output, holds it or is inside it; then, with `-Force` as
without, where what is there is a folder, a link (its target may be anything) or a read-only file, and
where the name does not end in `.zip`. A file carries no mark, so its name is all that says it may be
replaced, and a **new** zip needs that name too: an SDK packed to `sdk` could be written once and never
again. The ending is asked of the path as it was given and of the file it leads to, because Windows takes
`old.zip.` for `old.zip` and may know `thesis.zipped` as `THESIS~1.ZIP`; it is compared character by
character, `.ZIP` as good as `.zip`, and never by a language's rules, to which a character drawn as nothing
is nothing. A name Windows does not take as it is written is refused as a kit's is below, and so is a
place where no folder can be made. All of it is told before the old export is removed and before anything
is written, so a run refused for its `-Zip` leaves the old folder, the old zip and everything else as they
were. It is asked once more just before the zip is written, when the new SDK is whole and the old one gone:
what came there during the export (a file, without `-Force`; a link, a folder or a read-only file, with it
too) is refused and stays, and so does an old zip that a program holds open, which is found only there. The
SDK is then finished and has no new zip.

A build without the hotload capability, whose
`build/<preset>/game_modules/build_config.cmake` does not exist, is refused after that, and so is one
in which a third-party component's licence text cannot be found
([package notices](ci/package-notices.md#the-sdk)). A scene names the ruins kit that is generated
beside it, so by its `kit` alone it says where the exporter writes: one that climbs out of the output
(into it again by a link too), is a whole path, names a drive or a stream, has a name Windows does not
take as it is written (a dot or a space at its end, `aux`, a `?`, more than 255 characters), is
longer than the system takes a path (asked on every system, on Linux in bytes), or is not in the tree
and is called other than `kit.json`, the one name a kit is generated under, is refused with the scene's
name and its own before anything is written, and never moved to a place inside (T484).

**An old export goes only once whatever can be told without starting a program has been told**: the
refusals above, a scene, a folder of headers or a file of the tree that is not there, and an `-Out` that
holds the build it is exported from. Every question about the folder is asked again just before it is
emptied; what another program changes in it after that is not seen. What can still cost an old export is
found only after it has gone: one of the build's programs that does not start or fails (`engine-content`
for a kit, `engine-view` for the action map and its version), or a full disk. The folder then has the mark
and no `sdk.json`, and the next `-Force` replaces it. The old zip is there until the new SDK is finished
and goes just before the new zip is begun, so a full disk while that is written costs it.

The SDK's `README.md` describes it; in short:

| Path | What |
|---|---|
| `include/` | the public headers a module compiles against — exactly the directories the engine's exported build command lists (`core/*/include`, `foundation/hotload/include`), merged; nothing from any `src/` |
| `schemas/` | the schema root a module's `.schema` may import from |
| `bin/` | `schemac` (the schema compiler), `engine-view` (the preset's, shaders embedded), `engine-content` (the content tool, [below](#building-content-from-the-sdk)), `engine-host` and `engine-cli` (the protocol host and its client, [below](#a-games-own-tools-the-protocol-host)), `game/walk_poc.dll` (the worked example: run it before writing a line) |
| `cmake/` | `EngineGameModuleBuild.cmake`, the engine's build command, and a **relocatable** `build_config.cmake`: every path into the SDK is relative to the config itself, so the folder can be moved or unzipped anywhere ([hotload.md, "Building a module"](subsystems/hotload.md#building-a-module)) |
| `content/` | `test-scenes/desert-endless/` and `ruins-walk/` (with its ruins kit generated at export, since the tree never commits it), with every file each names, `sessions/walk-synthetic.jsonl` (recorded against the map below), `input-map.json`, the action map the SDK's engine-view flies with and its hash (`--dump-action-map`), and `materials/`, the material pack, when the exporting checkout had one ([below](#packaging-and-reading-what-comes-back)) |
| `tools/` | the three commands below, and `lib/GameContent.psm1` |
| `sdk.json` | the engine commit, whether it was dirty, the preset, the CPU baseline, the hotload ABI version, the export date, the scenes carried |
| `.engine-sdk-export` | the mark of an export (above) |
| `LICENSE`, `NOTICE` | the engine's Apache-2.0, which everything of the engine's in the folder is under |
| `third_party/` | `LICENSES.md`, the permissive third-party components its binaries link, at the path `NOTICE` names, and under `licenses/` the licence text of every component the build fetched |

```powershell
tools/build-module.ps1 -Source <dir> -Out <file.dll>                      # the engine's compiler, flags and schemac
tools/run-game.ps1     -Module <dll> -Scene <scene.json> [-Report <f>] [-Offscreen [-Frames n]] [-EngineArgs "<args>"]
tools/package-game.ps1 -ModuleDll <dll> -Scene <scene.json> [-Out <zip>]  # the zip a tester double-clicks
```

**The compiler is the exporting machine's, and it does not have to be yours.** `build_config.cmake`
records the compiler, flags, definitions and the MSVC environment of the machine that exported the
SDK, because a module has to be compiled with the engine's own flags (the CPU baseline,
floating-point contraction off, the runtime library) to run inside it. On a machine without that
compiler, `build-module.ps1` finds Visual Studio through `vswhere`, imports its x64 developer
environment and hands the command that machine's `cl.exe` with the same flags; a missing compiler
and no substitute is a sentence, not a failure to start `cl.exe`. It needs PowerShell 7, CMake 3.28
or later (on PATH or Visual Studio's) and Visual Studio 2022 or later with the C++ x64 tools.
**Linux is not covered by an exported SDK**: the suffix and the flags are the preset's, so a Linux
SDK would be a Linux preset's export, which nothing writes yet; a module built here runs on Windows.

## The template: a repository that builds, runs and packages

`tools/new-game-repo.ps1 -Name <name> -Out <dir> -Sdk <sdk dir> [-RelativeSdk]` instantiates
[`templates/game-repo/`](../templates/game-repo/README.md) into a new directory outside the engine
repository (refused inside it; `-Name` must be a C identifier, since it names the module, its schema
namespace and its DLL):

- `README.md` — how to build, run and package, where the engine is, what is not done;
- `engine-sdk.json` — the SDK's path (absolute, or relative with `-RelativeSdk`) and the fields of
  its `sdk.json` the game pins: **the one answer to "which engine commit is this game built against"**;
  moving to a newer engine is a new export and a deliberate change to this file;
- `src/<name>.schema` and `src/<name>.cpp` — a state of three fields (seconds survived, the world's
  time when the run began, times `interact` was pressed), `on_load` resolving the three tick fields
  it reads and one action, `game_tick` drawing one HUD line and one meter and ending the run after
  three game days, every part commented with what it is for and where the contract is documented;
- `build.ps1`, `run.ps1`, `package.ps1` — the SDK's three commands over this repository;
- `.gitignore` (`build/`, `*.dll`, `report.json`, `ddc/`, `*.hotload/`, `*.zip`) and `LICENSE.md`, a
  placeholder that says the licence is the author's and records what [ADR-0047](adr/0047-reference-games-are-licensed-apart-from-the-engine.md)
  chose for Desert Survival (GPL-3.0-or-later code, non-commercial assets, a trademarked title) without
  choosing for anyone.

`git init` and the first commit are the author's; the script runs neither.

### Where a game's derived data goes

**A host keeps what it derives under the derived-data root it is named, and an SDK's host should
always be named one** (T119; the rule, stated once, is [scene_gen](subsystems/scene_gen.md#the-derived-data-root)).
With no root named, a host falls back to the scene's own (the repository's `ddc/` above the scene,
else a `ddc/` beside it) or, for a document, the document's own; it never uses the working directory.
An SDK lives outside any engine checkout, so without a name each scene folder of a game would grow
a `ddc/` of its own. The template names one in every launch: `run.ps1` hands the SDK's runner
`-Ddc <repo>/ddc`, which `.gitignore` already keeps out, and `package-game.ps1`'s `run.cmd` names
`--ddc` inside the package's folder. A host started by hand (engine-view, engine-host, engine-editor)
is given `--ddc <repo>/ddc` the same way. `tools.game_sdk` (`tools/export-game-sdk.Tests.ps1`) reads
the template and fails when one of its launches, or a host command line in its README, names none.

### Building content from the SDK

**The SDK carries the content tool**, `bin/engine-content` (roadmap T233; the commands are
[apps.md, "engine-content"](subsystems/apps.md)), so a game builds a mesh into a container as a step
of its own, with its own numbers, rather than leaving it to the viewer's load on a cache miss, and
runs `matgen` for the engine's generated material sets ([matgen](subsystems/matgen.md)). It is a
static executable like `engine-view`, linking no third-party library the viewer does not.

**Outside a checkout, every root is named, for the content tool as for the viewer.** In the
engine's tree both find the derived-data root and the material pack by walking up from the
executable to the directory holding `AGENTS.md` (`geometry::find_ddc_root`,
`materials::default_pack_dir`); in an SDK there is usually none above them, so neither finds a root
by itself. They differ in what they do then: `engine-view` given no `--ddc` falls back to a `ddc/`
beside each scene ([above](#where-a-games-derived-data-goes)), while `engine-content` refuses —
`build --cache` with no `--ddc` and `matgen` with no `--out` each exit naming the flag — so the
content tool never writes beside the SDK. A command that would use the cache is given
`--ddc <repo>/ddc`, `matgen` is given `--out`, and a host reads the sets with `--materials`. **An SDK
unpacked anywhere under a folder that holds an `AGENTS.md`** (a workspace kept for agents, say) is
not outside a checkout to either tool: both would take that folder's `ddc/` and
`content/materials` by themselves, so keep an SDK out of such a tree or name every root anyway.
From a game repository, with the SDK at `$sdk`:

```powershell
& "$sdk/bin/engine-content.exe" build meshes/crate.gltf --cache --ddc ./ddc           # the entry engine-view --ddc ./ddc then loads without building
& "$sdk/bin/engine-content.exe" build meshes/crate.gltf build/crate.clusters           # or a container at a path of the game's
& "$sdk/bin/engine-content.exe" info build/crate.clusters                              # what it holds, one JSON line
& "$sdk/bin/engine-content.exe" matgen --out ./content/materials/generated            # the generated sets, once (minutes at the default size)
./run.ps1 -EngineArgs "--materials content/materials"                                  # a session that draws with them
```

**The viewer's load takes what the tool built** (checked 2026-11-25 from an SDK outside any
checkout): after `build meshes/ramp.gltf --cache --ddc ./ddc`, the SDK's `engine-view --offscreen
--mesh meshes/ramp.gltf --ddc ./ddc` reported that entry, `ddc/clusters/c047377eda7ff3af.clusters`,
as its summary's `load.meshes[0].path`, and the file was not rewritten; the only thing the run added
under `ddc/` was its pipeline cache. The load's own `cache` field (`hit`, `miss` or `file`) is in the
renderer's "mesh loaded" log line, which the default log level does not print.

The template has no content step of its own (no `content.ps1`): a game's meshes are the author's,
so these lines are where to start one. `--materials` names one directory, read as its own
`pack.json` with `generated/` behind it; a game that wants the SDK's fetched pack as well copies it
into `content/materials/` beside the generated sets.

### A game's own tools: the protocol host

**The SDK carries engine-host and engine-cli** (T239, the Toronto proof of concept's G-T63, whose
photo-matching tool had to run a host copied out of another build): a game's tool starts
`bin/engine-host` of the SDK it is pinned to, so it draws with that engine and no other, and
`shell/` beside `bin/` is the page `--listen` serves. Outside a checkout the host finds no
derived-data root by itself (as `engine-view` and `engine-content` find none), so the tool names one
under a root it gives the host leave to write, and names it again in every `render.load`: the
meshes' cache and the device's pipeline cache both go there (`<ddc>/pipeline-cache`), and the first
picture of a scene, which compiles the renderer's pipelines, is paid once per machine and driver
instead of once per process ([apps](subsystems/apps.md), "engine-view's pipeline cache").

```powershell
& "$sdk/bin/engine-host.exe" --listen 127.0.0.1:0 --root work=$here/work:rw        # prints its port and token
# then, over the socket: render.load {"scene":"<work>/scene.json","ddc":"<work>/ddc"}, render.capture ...
& "$sdk/bin/engine-cli.exe" --root work=$here/work:rw gpu.adapters                  # one call, a host of its own
```

The listener binds loopback only: a non-loopback address is refused, never bound.

## Rules that keep a run replayable

A recorded `--game` session replays to the same module state, offscreen or in a window, as long as
the module keeps to these — they are the contract's determinism paragraph in the author's words:

- **No wall clock.** The tick's `dt`, `world_time_s` and `sky_time_s` are the only time; the ABI
  has no clock to read, and `std::chrono` or `time()` would make a replay diverge. Read `dt` from
  the view in f64, not the f32 argument, which drifts a part in ten million a tick when summed.

**The day's length and the world's rate** (2026-10-20, roadmap R88; the engine's
[clocks](subsystems/renderer.md#one-world-clock-and-the-days-length)). A game has two clocks to read
and two rates to set. **`world_time_s` is the world clock** — real seconds, scaled by the world rate
— which every animation in the engine runs on (the water, the smoke and the fire's flicker, the
trees' sway, the cloud drift) and a module animates by too. **`sky_time_s` is the sky's hour**,
absolute game seconds since the world's epoch — midnight in the solar form, the scene's own date and
time under a sky by place and civil time (W185) — and `day_fraction` where the sky stands in its
day, 0 at that clock's midnight in both forms (a civil sky at 15:00 reads 0.625 at game time 0): count days, schedule a night, by these. **A game sets its day's length**: the length of a
game day in real seconds, `--day-length` (or `--sun-rate`, the same said as `86,400 / length`) on its
run line and `-DayLength` (or `-SunRate`) to `package-game.ps1` — a sixty-minute day is 3,600, and
every animation stays at real speed whatever it is. **The dunes' time-lapse** is `--time-rate`
(`-TimeRate`), game seconds of sand a world second: 1 is real geology, which a desert sees move over
weeks. **The world rate is for looking, not for a game's design**: 1 by default, `--world-rate` or
`,` and `.` in the window scale it — a pause, slow motion, a fast-forward that runs the dunes and the
smoke with it — and the sky keeps its pace through all of it, so a tester can inspect what the world
does at any speed. A module that reads the rate (`GameTick.world_rate`) and the day's length
(`day_length_s`) can say so on its HUD; it never needs to divide by either.
- **Nothing allocated in `game_tick`.** The HUD's lines go through a stack buffer the host copies;
  the module's state is the one object the host allocated when it loaded the module. A module that
  allocates per tick is not wrong, only slower and harder to reason about; a module that keeps
  state outside the struct loses it at the next rebuild.
- **The state is the one object.** Everything that must survive a rebuild or a save is a field of
  the schema struct; globals are scratch that a rebuild resets (`walk_poc` keeps a cosmetic HUD
  number in one, refreshed each second, and nothing else).
- **Compile with the SDK's flags.** `build-module.ps1` does; a module compiled another way (another
  baseline, contraction on, another runtime library) may load and compute different floats from the
  engine's, or not load at all.
- **Read actions from the tick's masks** (`actions_pressed`, `actions_held`, `actions_released`,
  through `action_set(value, bit)`), never from the keyboard: a replay has no keyboard.
- **Pin the action map by its file, not by a number in a test.** Which key is `interact` is the
  action map's, and a recording names the map's hash in its header; a replay against another map
  is refused naming both hashes, because the same key would mean another action. The SDK carries
  the map its engine-view flies with as `content/input-map.json` (written at export by
  `engine-view --dump-action-map`, with its `hash`), `run-game.ps1` and the template's `run.ps1`
  pass it as `--input-map`, and the SDK's synthetic walk is recorded against it. A game's test that
  needs the hash reads that file's `hash`; a hash typed into a test is the next SDK's mismatch, and
  until 2026-10-18 the SDK's walk named the first revision's map — the one with no `interact` —
  so an offscreen run never pressed E for the module at all.

## The action map and the HUD's elements (hotload ABI 4)

ABI 4 (2026-10-18) appended services and **loads a module built against 3 unchanged**: an SDK
upgrade that only adds a service no longer forces a rebuild. A module built against 4 that wants
to run on an older host checks `ENGINE_HOTLOAD_HAS(api, hud_element)` (the helpers do, answering
`Unsupported`). What 4 adds for a game:

- **Structured HUD elements**: `hud_element(context, element)` with a `HudElement` — an id of the
  module's, an anchor (the nine points of the safe region), an offset, an alignment, text, a colour,
  a font size, an outline, an optional panel, visibility — kept by the host until `hud_remove` or a
  new run, so a prompt is said when it changes (saying it every tick is allowed). **Lengths are in
  pixels of a 1080-pixel-high picture at 100 %**; the host scales them and keeps the font legible,
  so a module never sizes anything to the window. `walk_poc`'s `[E] Pick up` is the example:
  centred, 80 px below the middle, 28 px, a 2 px outline, no panel.
- **The graphics the session drew with**: `graphics_state(context, state)` names the resolved
  raster path, shadows, present mode, display, resolution and tier, with the reasons a setting is
  not what was asked (a device with no ray queries draws cascaded shadow maps), so a game can say
  so on its options screen; `request_graphics` records a change for the next session and refuses
  one the machine cannot make. Nothing is applied to a running session but the white and the
  accumulation.
- **The scene's white** (ABI 14, 2026-12-22;
  [apps.md, "The scene's white, moved by a game"](subsystems/apps.md#the-scenes-white-moved-by-a-game)):
  where the scene file names a `white` in its `sky`, `request_graphics` with a `white` (`off`, `sky`,
  `d50`, `d55`, `d65`, `a`) and a `white_degree` in [0, 1] balances the next frame to it, as a
  camera's white balance does. Ask each tick with another degree to fade; name `D65` in the scene to
  start neutral. `graphics_state` says `white_movable` 0 where a request would be refused.
- **The frame accumulation as a setting of your own** (ABI 15, 2026-12-25;
  [apps.md, "The accumulation, switched by a game"](subsystems/apps.md#the-accumulation-switched-by-a-game)):
  each frame sampled a little aside and gathered over time, which smooths edges and shimmer. An
  options screen turns it on and off in the running game:

  ```cpp
  GraphicsState now;
  if (graphics_state(context, now) == Result::Ok) {
    const bool on = std::strcmp(now.accumulation, "on") == 0;
    // Grey the line out where `accumulation_movable` is 0; `accumulation_reason` says why, or that
    // it is set on and the card had no room for it ("no memory").
    if (now.accumulation_movable != 0 && toggled) {
      GraphicsRequest request;
      std::snprintf(request.accumulation, sizeof request.accumulation, "%s", on ? "off" : "on");
      if (request_graphics(context, request) == Result::Ok) state.accumulation = !on;
    }
  }
  ```

  The setting reads back at once and the picture follows within a moment. Keep the player's choice
  in your own state and ask for it on the first tick of a run. A benchmark, a capture and a run that
  names the accumulation refuse; a replay answers as the recorded session did and draws without it.
  Never let the simulation read the reason: it is that machine's.
- **A saved run resumes where it was** (not an ABI change: the state file's version 2):
  `--game-state` keeps the walker's pose, its speed scales and the clock beside the module's state
  and props, and a live session from it starts there with the sky where it stood; a recording of
  that session carries what it restored, so its replay is a replay whatever the file holds by then.
- **The report says where each element stood**: `game.hud_elements` lists every element — the
  `hud_text` lines and `hud_meter` meters under the host's reserved ids, then the module's — with
  its last state and `bounds_px`, so a test asserts its prompt was on screen and where without
  reading a picture.

## The characters: actors and the ground (hotload ABI 5)

ABI 5 (2026-10-19) appended services again and loads modules built against 3 and 4 unchanged. A
**character** the scene file holds is an actor once its instance has a `"name"` and animates (an
`animation` block): `actor_find(context, "surveyor", actor)` in `on_load` refuses the load if the
scene spells it otherwise, and the handle — the instance's index — is what the module keeps in its
state. At a tick, `actor_place` stands it (level, its scale kept), `actor_play` changes its clip
with a cross-fade, `actor_stop` fades it to its rest pose, `actor_speed` sets its rate, and
`actor_state` reads back where it is, what it plays and the hash of its pose; `ground_height(x, z)`
is the height the walker would stand on, so a tortoise ambles over the dunes rather than through
them. **On a slope** (ABI 8, 2026-10-31): `actor_place` stands the character level, which on a hill
puts a deer's feet in it. `ground_sample(x, z, sample)` answers the height and the ground's unit
normal in one call (its `footprint_m` is how far apart the slope is read: 1 m by default, about the
animal's body length for a body that should follow the hill), and
`actor_place_aligned(actor, position, yaw, up, max_tilt_rad)` stands the character at the position
turned `yaw` and then tipped so its +y is `up`, held to `max_tilt_rad` (0: 30 degrees from vertical).
Hand it the normal `ground_sample` gave. A host older than ABI 8 answers both `Unsupported`; place
level with `actor_place` then. `actor_state` reports the `up`, the tilt and whether it was held.
Everything is applied at the tick it is asked for, so a replay with the same module is the
same walk; `--game-state` keeps where every actor stood and what it played, and a resumed run puts
them back. Two limits, both the renderer's for now: a scene that also declares `props` (or streams
a world) answers `actor_place` with `Unsupported`, and `actor_spawn` — a character made at run time —
answers `Unsupported` everywhere ([apps.md, "Actors"](subsystems/apps.md#actors-the-characters-a-game-moves)
says what each needs). An actor does not collide: check reach from `actor_state`'s position.

**How far a character keeps moving** (ABI 11, 2026-11-14,
[animation.md, "The LOD policy: what the eye can see"](subsystems/animation.md#the-lod-policy-what-the-eye-can-see)).
The engine animates a character finely while its limbs travel more than a few pixels on the screen,
skins it while they travel more than one, and draws its rest pose past that: a deer at 3840 × 2160
keeps moving to about a kilometre, half that at 1080p, with nothing for the game to set. The travel
is measured from the character's own skin and clip, so an imported glTF gets the same rule. When a
character is conspicuous beyond its size — a bird against an open sky — or not worth its pixels — an
idle prop — give it a **bias**: in the scene, `"animation": {"clip": "fly", "lod_bias": 4}`; at run
time, `actor_lod_bias(context, actor, 4.0f)` (0 to 64; 1 the rule alone, 0 always the coarsest). A
crowd past the frame's budget (`animation.lod.full_max`, `animation.lod.skinned_max`) keeps the
nearest and largest on screen fine and reports how many fell back in the run's summary. **Clips by
name, and a phase-matched change**: `actor_clip_info(context, actor, k, info)` answers how many
clips the character has and clip `k`'s name and duration (no more probing with `actor_play`), and
`actor_seek(context, actor, seconds)` puts the playhead of the clip it is heading for — so a walk
turns into a run in step by playing `run` with a fade and seeking it to the walk's phase
(`actor_state`'s `playhead_s` over the walk's duration, times the run's). A host older than ABI 11
answers the three `Unsupported`. `engine-view --animate` now runs `--offscreen` and with
`--marker-captures`, so a scene of several animated characters can be checked in captures with no
module driving them.

## Asking the world: casts, the water and somewhere to perch (hotload ABI 10)

ABI 10 (2026-11-14) appended four services and loads modules built against 3 to 9 unchanged
([apps.md, "What a module can ask the world"](subsystems/apps.md#what-a-module-can-ask-the-world)).
**Casts**: `cast_ray(context, origin, direction, length, hit)` and `cast_sphere(…, radius, hit)` meet
what stops the walker — the ground, every placement's collision, a tree's trunk and load-bearing
limbs, never its leaves — and say where, the normal (facing the cast), the distance and what it was
(`WorldHit::Ground`, `Instance` with its index, `Placement` with its entry). Set `k_cast_water` in
`hit.flags` and water stops it too. They see only the tiles the collision holds round the walker
(about 48 m): `hit.covered` 0 means part of the cast was not looked at, so a miss there is not a
clear path. **The water**: `water_at(context, x, z, sample)` says whether the point is wet, the
surface's level, the depth and the water's velocity (a stream's flow; zero in a pond) — dry is an
answer, so an animal can choose water, avoid it, wade or drink. **Somewhere to perch**:
`supports_near(context, point, radius, min_size, out, capacity, query)` fills `out` with the places
a small animal can stand within the radius, nearest first: the **perches your meshes declare**
(name a node in Blender `perch` or give it a custom property `perch` with `size_m`, and the import
reads it), then a generated tree's **limbs and branches** (the `part` it names is the branch the
renderer sways, for a later perch that rides it), then **the top of anything else** (a rock, a log, a
wall). Each support's `up` and `size_m` say how to stand there; `min_size` leaves out the twigs a
foot will not hold (it is a width: a limb's diameter, a perch's size, a top's width across), and
`radius` is measured in three dimensions to the support's own point. All four allocate nothing,
change nothing a replay walks, and answer `Unsupported` on an older host (or, for the casts and
supports, in a session whose walker has no collision). **ABI 12** (2026-11-15) added to each support
`along`, the branch's direction there (face along it or sit across it; zero for a perch or a top),
and `placement`, the piece's name in the world: **key a reservation by `placement`**, not by
`instance` and `entry`, because in a streamed world every tree of one entry has the same entry and
no instance. A module built against 10 or 11 still gets its 72-byte records; check `flags` for
`k_support_has_along` before reading the new fields on a host you did not build against.

**Doors** (ABI 13, 2026-11-18; [apps.md, "Doors a module answers for"](subsystems/apps.md#doors-a-module-answers-for)):
a building's declared leaves are doors the walker opens with `interact`. Export `game_door` to
answer for them — return 0 to keep one shut (a lock, a story beat) — and use `door_nearest`,
`door_state` and `door_toggle` for doors of your own; keep a door by its `key`, which names the same
door in every session over the scene. A module without `game_door` lets every door open.

**The wind** (ABI 13, 2026-11-20; [apps.md, "The wind a module reads and sets"](subsystems/apps.md#the-wind-a-module-reads-and-sets)):
`wind_state` reads the session's wind — its mean, direction, forced gust and the speed with it —
and `wind_set` and `wind_gust` change it from the tick you call them on, as the `;`, `'` and G
keys do; the trees and the water answer it. A storm a game scripts is calls at ticks, so a replay
with your module has the same wind. The template's HUD shows the wind's speed.

**Sound** (2026-11-21, roadmap S111; [apps.md, "Sound a module plays"](subsystems/apps.md#sound-a-module-plays)):
your scene declares its clips in a `sound` block — a WAV (16 or 24 bit PCM or float, mono or
stereo, any rate), FLAC or MP3 beside the scene, or a generated `recipe` (a tone, a chirp, a noise
burst) that needs no file:

```json
"sound": {"clips": [{"name": "chirp", "recipe": {"kind": "Chirp"}, "min_m": 2, "max_m": 80},
                    {"name": "door", "path": "sounds/door.wav", "gain_db": -3}]}
```

`sound_clip(context, "chirp", clip)` in `on_load` finds one by name (`NotFound` refuses the load,
`Unsupported` is a scene with no block, a plain answer); `sound_play(context, clip, position or
k_sound_2d, gain, voice)` plays it once at a world position or on the listener, and
`sound_stop(context, voice)` fades it out. **The voice is the host's count, and `Ok` whether or not
anything was heard**: the player may have sound off, or no device, and your state must not care,
so a run replays the same either way. There is no call that asks whether a sound has finished: time
yourself by ticks. The licences of recordings you ship are yours to keep clear (the owner's rule for
the engine's own needs: CC0 or one that excludes nobody — no non-commercial, no no-derivatives
terms). engine-view plays sound on the default device in a window (`--audio auto`), not offscreen;
`--audio null --audio-out heard.wav` writes what a session played to a file, which is how a test of
your game listens. The template plays its `chirp` on E when your scene declares one.

## Water a scene's wind moves

Roadmap W221 (2026-12-11; the rule is [water.md, "The scene's wind"](subsystems/water.md#the-scenes-wind),
what is read and why is [the small-water page](experiments/small-water-under-wind.md)). A pool, a
pond or a fountain's basin moves with the wind when the scene names a wind under its sky and the
water is a **water body** (a flat mesh with a water material is not: it stays a mirror). Nothing
of a game module is needed:

```json
"sky": {"wind": {"speed_m_s": 4.2, "to_deg": 0, "roughness_m": 1.0}},
"water": [{"name": "pool", "level_m": 92.9, "shape": {"polygon": [[0, 0, 0], [40, 0, 0], [40, 0, 18], [0, 0, 18]]}},
          {"name": "basin", "level_m": 93.4, "shape": {"circle": {"center": [60, 0, 9], "radius_m": 1.5}}}]
```

- **Every body follows it** (`wind_follow` is true by default): the scene's speed and direction
  replace the body's own `wind_m_s` and `direction_deg`. A closed body's waves grow over **its own
  reach of water along the wind**, never more than `fetch_km`, so the same wind gives a 40 m pool
  waves of about 1.4 cm at a third of a second and a 3 m basin ripples of a few millimetres.
  `wind_follow: false` keeps the body's own `wind_m_s`.
- **A wind can vary** (`track` through the day, or a `climate`): the water's sea grows and calms with
  it. **A body only answers a wind that changes during the session** (the `;` and `'` keys, a
  module's `wind_set`, the hand tunable) **if it drew waves at load**: a body loaded under a calm
  draws its own sines all session.
- **Calm is not glass by default**: with no wind, or `speed_m_s` 0, a body draws the block's four
  sines (`wave_amplitude_m` 2 cm, `wave_length_m` 2.5 m). For a still mirror set
  `"wave_amplitude_m": 0`.
- **A lee** comes from the wind field (`sky.wind.field`, [wind_field](subsystems/wind_field.md#the-wind-at-a-place-as-it-is-read)),
  built from the instances' **declared collision boxes**; a large scene names the area it wants
  (`area_m`). Each body then takes one wind, its area's, for the whole surface. Right behind a block
  the field's floor wind currently blows back at about the open wind (roadmap W230), so a pool
  there is not yet calmer than one in the open.
- **Light air and the shortest ripples** (roadmap W338, stage 1): with the tunable
  `renderer.water.ripples` set (off by default; read when the scene is read), water under 0.6 m/s
  is glass, a breeze's sea comes in by 1.5 m/s, and a basin's millimetre ripples take surface
  tension's wavenumber and speed. Off, every body draws what it drew before.
- **Cat's paws** (roadmap W338, stage 2): with `renderer.water.gusts` set beside
  `renderer.water.ripples` (the gusts are off by default; read with the scene), those of a light wind
  cross the water as dark patches 8 m long that run with it. The model takes a gust as a share of
  the mean wind, so they show from about 0.5 m/s, and a body has them only if it drew waves at
  load.
- **Not there yet** (roadmap W338, stage 3): no calm strip across part of a body; nothing from a
  fountain's jets falling into its basin.

## The HUD, and how far `nearest_placement` sees

The HUD is a proof-of-concept panel, not the game UI framework
([apps.md, "The HUD, provisional"](subsystems/apps.md#the-hud-provisional)): the host clears it at
the start of every tick, so a module says each tick what it shows — **16 lines of 95 characters and
8 meters**, more is dropped — laid out as one fixed panel at the top left, meters first (a name and a
bar with `value / max`), then the lines in order. Nothing on it takes input. On an HDR output it is
drawn at paper white (`--paper-white-nits`): white text is the display's paper white, never the
top of its curve.

**Your own art and type** (hotload ABI 6, 2026-10-19): ship the files in the game's content
directory — beside the scene file, or beside the module — and name them by a relative path.
`hud_image(context, image)` places a `HudImage` (a PNG or JPEG, at a size in 1080p pixels, tinted,
with nine-slice borders so one small panel graphic stretches to any box with its corners kept) and
`hud_font(context, "hud/title.otf", 48.0f, font)` loads a TrueType or OpenType font, a handle a
`HudElement`'s `font` names; `letter_spacing_px` and `shadow_offset_px`/`shadow_color` style the
text. Elements are drawn in the order they were first placed, so place a panel before the text on it.
A missing file is `NotFound` — a plain answer, so a module runs without its art — and the walk_poc
fixture shows both ([apps.md, "The HUD, provisional"](subsystems/apps.md#the-hud-provisional)).

`nearest_placement(kind, radius, &position, &distance)` answers the nearest placement of a scatter's
or the ruins' kind within `radius` metres of the walker's feet, measured over the ground, from the
tiles the world has streamed in ([apps.md, the services](subsystems/apps.md#the-game-contract)): a
few metres round the walker is always the generators' own answer, while a radius past the innermost
ring sees only what has streamed in so far — so a module looking far should say so on its HUD rather
than decide on it, and a scene that streams no world answers `NotFound` to everything.

## Packaging, and reading what comes back

`./package.ps1` (the SDK's `package-game.ps1 -ModuleDll build/<name>.dll -Scene <scene>`) makes the
zip a tester unzips, double-clicks `run.cmd` in, plays, and sends **one file** back from:
`report.json`, written at exit whichever way the run ended ([apps.md, "--report"](subsystems/apps.md#--report-what-a-tester-sends-back)).
The scene is the SDK's by default; a scene of the game's own (a directory in the repository holding
`scene.json` and what it names) is carried with that directory's content
([apps.md, "package-game"](subsystems/apps.md#package-game-a-zip-somebody-else-double-clicks)). The far
end needs a Vulkan driver and the Visual C++ redistributable, which the package's `README.txt` says.

**The material pack.** When the checkout the SDK was exported from had a material pack fetched
(`tools/fetch-materials.ps1`; [materials](subsystems/materials.md)), the SDK carries it as
`content/materials/` with its `LICENSES.md` (`sdk.json`'s `materials`), and `package-game.ps1`
puts it in the zip and passes `--materials` to engine-view, so a tester's palms and rocks draw the
same default sets as the author's — the bark, the fronds and the stone instead of flat colours. A
recipe of the game's own that names its own images keeps them; one that names none takes the
pack's role. Running from the SDK by hand, pass it on: `tools/run-game.ps1 ... -EngineArgs
"--materials content\materials"`. The pack's images are generated sets whose licences are in its
`LICENSES.md`; a game that ships them ships that file with them.

**The licences.** A package carries the engine's `LICENSE` and `NOTICE` and the licence text of every
third-party component the engine's build fetched, or it is not made. The script takes them from the
SDK, which was exported with them ([package notices](ci/package-notices.md#the-sdk)). They cover
engine-view; the game's own licence is the author's to add.

Reading a report: `exit` says how the run ended — `reason` is `end_run` when the module ended it (the
object it handed `end_run` is `game.result`), `game_error` when the module failed (`game.error` has
the line), `closed` or `escape` when the tester did, `error` when the engine could not run
(`exit.error` names the stage: `scene`, `device`, `game`); `machine` is the adapter, driver, Vulkan
version, device tier, OS, CPU and the engine's build; `frames` the frame-time spread; `walk` how far
they walked; `game` the module's block — `ticks`, `reloads`, `hud` (the last tick's lines and
meters), `state` (the state as its descriptor writes it), `clock`, `placements`. **An engine problem
is `exit.error` with a stage, and `machine`**: a report whose `exit.reason` is `error` with
`device: false`, or whose frames are tens of milliseconds on a named adapter, is the engine's to
look at — send it, with `machine`, to the engine's roadmap as a row. A `game_error` is the module's.

## What an author still needs the engine checkout for

Plainly: **nothing, to build, run and package a module against a given engine build** — the SDK and
the template are enough, on a Windows machine with Visual Studio. The checkout is needed to **make**
an SDK (`tools/export-game-sdk.ps1` runs from a built preset), to move a game to a newer engine
(export again), to read the documentation the SDK's `README.md` and `sdk.json` point at (the
contract, this page, the hotload page; the SDK carries the headers, not the docs), and for anything
on Linux. The content build is not among them since T233: the SDK carries `engine-content`
([above](#building-content-from-the-sdk)).

## Not there yet

The runner's limits are its own page's ([apps.md, "--game"](subsystems/apps.md#--game-running-a-game-module)
and ["The HUD, provisional"](subsystems/apps.md#the-hud-provisional)); of the kit's own:

- **No Linux SDK.** The export is one preset's, and every preset built here is Windows; a Linux
  preset's export is the same script with `.so` and the Linux flags, not written, and `tools.game_sdk`
  passes there without running; the exporter's refusals (`tools.game_sdk_refusals`) run there too.
- **The offscreen walk is synthetic**: its header is the committed fly session's camera with the
  exported map's hash and the walker's default numbers written by the exporter; when `walk.h`'s
  version moves, engine-view refuses the recording naming both versions, and the exporter has to
  follow.
- **The documentation is not in the SDK**: `sdk.json` names the pages by path at the pinned commit.
- **One game action set** (`interact`, `use`, `game_1`..`game_4`), and the HUD above.

## Testing

`tools/export-game-sdk.Tests.ps1` is two CTest tests (T489): `tools.game_sdk_refusals` (`-Part refusals`), which needs
no build and holds no lock, and `tools.game_sdk` (`-Part build`), with the end-to-end tests' locks and
skip code; by hand, with no `-Part`, it does both ([why two](ci/what-to-run.md#two-gpu-chains)). `tools.game_sdk` runs the whole loop from the build it is in: an SDK exported into the test's scratch
directory, the template instantiated from it, the module built through the repository's `build.ps1`
over the relocatable config, run offscreen for 20 frames through `run.ps1` with a report whose
`exit`, `machine`, `frames` and `game` (the name, 80 ticks, the HUD's line and meter, the walk's E
press reaching the module once through the exported map, the HUD's elements listed) are checked,
the exported `content/input-map.json` checked against the synthetic walk's header digit for digit,
packed with the SDK's `package-game.ps1` on `-ModuleDll` and the zip's `package.json`, `run.cmd` and
module checked, then a scene of the repository's own packed and found under `content/<its directory>/`;
the SDK's container headers compiled, with its own compiler, flags and `include/`, under a module's globals named `capacity`, `size`, `count`, `data` and `index` with every container instantiated, no warning allowed (a game author's module failed on C4459 against batch 69's SDK);
plus the refusals that need the build. 61 checks, 127 s in `msvc-debug` on 2026-10-18 (the module's build 16 s, the
run 77 s, the package 5 s; 56 checks and 74 s before, on a quieter machine) on the RTX 5090
beside five other agents' builds; it passes with a sentence and runs nothing where the
build has no hotload capability. **`tools.game_sdk_refusals` needs no build** (T481, T484, T488, 2026-12-29: 370 checks, four of
them T489's on the two tests' declarations and on `-Part`, 345 to 358 s over three runs on a shared machine): a copy of the exporter in a stand-in repository inside a scratch directory is
given that repository, the folders that hold it and folders inside it, by absolute and relative paths,
through `..`, another case, links, a PowerShell drive, a stream's name and a share, a zip over one of
its files, and two neighbours whose names begin alike, each with `-Force` and without, and every file,
folder and link there is compared after each. A folder with a link to the stand-in in it is then removed
as the exporter removes one, and the stand-in is whole. A second stand-in, with a build of a few words a
file and a folder where its `engine-content` would be, so that nothing of it can be started, holds the
mark: an empty folder, a marked one, an export and a removal each stopped part way are
replaced, nothing outside them touched, and a removal stopped at `sdk.json` has taken nothing; a missing
scene, header folder, schema folder or file of the tree is refused with the old export whole, and so is an
output that holds the build; a caller
standing in the folder, by either of its places or by a link, is refused with nothing gone; an export with no mark, another checkout, a file, and a mark
that is a folder or a link are refused and unchanged, by every kind of name; a mark in the repository,
the folder that holds it or one in it buys nothing. A `-Zip` over an old zip without `-Force`, over a
file of another name, a folder, a link or a read-only file, and by a name that only looks like `.zip` or
that Windows takes for another, is refused with the old export, the file and its time as they were, and
names that only look like those are not (T488). A scene whose kit would be
written outside the output, or could not be written as it is named, is refused with nothing made anywhere,
and those that stay inside are not (T484). No `-Out` of the script may name a real checkout, and the first stand-in
has no build, so a broken refusal stops before the removal there. With a build, the finished SDK is
exported over once more, and so is its zip. The SDK it exports from `msvc-debug` is 33 MB (a 32 MB Debug `engine-view`),
87 files. T233 (2026-11-25) added seven checks, which run before the module is built because they
open no device: `bin/engine-content.exe`, `NOTICE` and `third_party/LICENSES.md` are there, and from
the repository the SDK's tool builds a committed mesh (`content/test-scenes/tree-bases/ramp.gltf`)
into its `ddc/`, `info` reads it back, `matgen` writes one set at 64 texels into its
`content/materials/generated`, and `matgen` with no `--out` refuses. Exported from `msvc-release` the
SDK is 99.5 MB in 102 files and its zip 32.4 MB, of which `engine-content` is 25.4 MiB and 9.5 MiB
compressed. T239 (2026-11-27) added two more: `bin/engine-host.exe` and `bin/engine-cli.exe` are there, and the SDK's `engine-cli` starts the SDK's `engine-host` outside any checkout and lists `render.load` and `render.capture`; with them the SDK exported from `msvc-debug` was 217.5 MB. T458 (2026-12-24) added the licences: the texts are in the SDK and in the zip packed from it, and an export from a build with a component's text missing exits 2 and leaves nothing, or leaves the SDK that was there. Those cases have not been run on a built preset yet.

The window host also exposes `GameTick.render_frame_ms`, `render_frame_serial` and
`render_elapsed_s` (tick schema v3). These are observation only: the last wall-clock
start-to-start render interval including present/pacing/waits, its serial, and the
sum of intervals in seconds. Zero means unavailable (startup or offscreen replay).
FPS is `1000 / render_frame_ms` when positive. They do not measure GPU duration or
physical scanouts and must not drive gameplay or deterministic state. Use the render
elapsed clock to refresh a diagnostic HUD even when world time is paused. Resolved
`graphics_state` dimensions follow the renderer after a resize/fullscreen change.
