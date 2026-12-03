# A run's one pipeline cache

Roadmap T269 (batch 83, 2026-12-02). A gate starts three Windows suites in its first wave and a
fourth in its second, and every suite's water tests compile the water resolve's pipelines in the
case that first draws with them: in gate b82 the traced resolve with terrain took the card 275 s in
`msvc-no-ecs` and 286 s in `msvc-debug`, its siblings 88 to 94 s each, about 560 s a suite
([what to run](what-to-run.md#parts-dealt-by-cost), T268). The same SPIR-V, the same card, the
same driver, compiled once a suite. This page says why the driver's own cache did not answer the
second suite, what the engine does about it, and the lines a gate needs.

## Why the driver's cache did not answer

A test keeps no pipeline cache of the engine's (T239: the test main sets `ENGINE_PIPELINE_CACHE=0`
for every test process and every process a test starts, so nothing writes a checkout's
`ddc/pipeline-cache/`), so a second compile of a pipeline is answered by the driver's own disk cache
or by nobody.

**What the driver keeps, read on 2026-12-02 and 03** (the RTX 5090's driver on this machine; its
folder `%LOCALAPPDATA%\NVIDIA\GLCache` read for names, sizes and times, never written, cleared or
moved). One directory for the adapter, and in it `.bin`/`.toc` pairs named by a 64-bit hash. At
21:50 the nine pairs came to 1,023 MB and every file but one had been created that day: **the folder
is held at 1 GiB** (NVIDIA's developer forum gives 1,024 MB as the OpenGL and Vulkan disk cache's
default since about driver 460; a secondary source, the driver's own notes were not read), and a
file that grows makes room by removing the files written longest ago, whole: the first case run below
grew one file by 22 MB and three others went (6.8, 23.4 and 0.03 MB, the three oldest-written),
leaving 1,065 MB.

**The water tests' pipelines were in one family shared with other processes.** One hash had two
files, `…fc` of 898.6 MB, created on 2026-11-28 and last written at 00:51 that night, and its sibling
`…fd`, 21.8 MB, last written at 00:57; both by someone else's processes before this row ran anything.
The case that compiles the traced water resolve with terrain (`water reflect: a far bank of sand
under the masks reflects as sand, not the first layer`), run from this row's freshly built tree in
`msvc-debug`, made `visibility_resolve_rt_water_terrain` in **89.6 ms** (the log's `gfx.pipelines`
line; not from the engine's cache, which was off) and grew `…fd` to 44.0 MB; run again at once,
110.4 ms. Its case's own seconds, 286.8, were the wait for the GPU lock behind three other rows'
devices: **a case's `--duration` includes the wait for the card**, and the creation's own time is
the `ms=` of its `gfx.pipelines` line in the same log. Every engine process names itself
`game_engine` to the driver (`VkApplicationInfo`, in `adapter.cpp`, `device.cpp` and
`display_probe.cpp`), so the application's name tells no two of them apart.

**The driver keys its cache by the executable's file name** (the same night, after the forest
window, the same case and build). A copy of `engine_water_tests.exe` at another path, in a scratch
directory, made the resolve in 77.3 ms; the same copy renamed (`t269_renamed_tests.exe`) compiled it
for **523.5 s**. So the path does not matter and the name does: `engine_water_tests.exe` in
`msvc-debug` and in `msvc-no-ecs`, in the gate's worktree and in every agent's, is one family of
files, and so was everything that grew it to 898 MB since 2026-11-28.

**So the second suite's compile was the size limit's.** The family is one or two files among every
other executable's, and the folder keeps 1 GiB by removing whole files, the longest unwritten first.
Between two suites of a gate hundreds of other test executables write their own families, and a
family the size of the water's is either removed whole or is most of the gigabyte itself; gate b81's
`msvc-debug` found two of the compiles and gate b82's, 87 minutes after `msvc-no-ecs`, none. Nothing
the engine can set changes the limit (it is the driver's setting, which no row changes), and a
family's second file (`…fd` beside `…fc`) looks like what a process gets when the first is in use,
which would split what concurrent processes of one executable write (read from names and times
only; not settled).

## What a run does instead

**One environment variable, read by the test main alone**: `ENGINE_TEST_PIPELINE_CACHE` names an
absolute directory of the run's own (`k_test_pipeline_cache_env`, `tests/support/test_environment.h`).
With it absent a test run is what it was: every test process gets `ENGINE_PIPELINE_CACHE=0`. With it
present the main gives `ENGINE_PIPELINE_CACHE=<dir>/<the test executable's name>`
(`pipeline_cache_switch`), and `gfx::Device::create` reads an absolute path there as the directory
the device keeps its cache in, in place of the one its options name and also where they name none
(`gfx::effective_pipeline_cache_dir`; [gfx](../subsystems/gfx.md#the-pipeline-cache)). Every device a
test opens, and every device of every engine-view and engine-host it starts, then loads the file the
last device of that executable wrote, whichever preset's tree, part or suite that was, and writes it
back when it grew.

- **One file per test executable, not one for the run.** A device loads what its executable's cases
  made, not every suite's pipelines: `engine_water_tests` in `msvc-debug` and in `msvc-no-ecs` share a
  file (the name is the same, the SPIR-V is the same), and the renderer's tests do not load the
  water's. The file's own name is the device's identity as before (`<vendor>-<device>-<driver>.bin`),
  so the weaker card's profile on the same card shares it, and another card or driver is another file.
- **The GPU lock orders the writes.** A test's device holds the machine's GPU lock from just before
  it is created to just after it is destroyed, and writes its cache inside that hold, so the devices
  of two test processes never overlap and the next suite's device loads what the last one wrote. Two
  devices can still overlap inside one process tree (a case's own two devices, a test and the host it
  started), so **a write first merges the file as it stands** into the device's cache
  (`vkMergePipelineCaches`), and a device that loaded before another's write keeps the other's
  pipelines rather than dropping them with the file it read. The write itself is the cache's as
  before: a temporary file renamed over the target, so a reader sees the old file or the new, and a
  refused rename is a write lost, never a file torn.
- **What a cache holds is a hint, never an answer**: the driver looks a pipeline up by its own key
  over everything the create call says and compiles on a miss, so a file can make a creation faster
  and never different. The cases draw with the pipelines the tree builds; nothing is skipped.

`domain/gfx/tests/pipeline_cache_tests.cpp` holds it: the switch's values and the main's directory
per executable (CPU only), and two devices on one empty directory each making a pipeline of its own,
writing in turn, with a third device finding both in the file by the driver's creation feedback (the
case fails without the merge: the second write drops the first device's pipeline).
`apps/engine_view/tests/view_tests.cpp` holds that an engine-view a test starts keeps its cache in
the run's directory and not under the `--ddc` it was given, and none at all with no run's directory.

**Measured** (2026-12-03, `msvc-debug`, the case above): with `ENGINE_TEST_PIPELINE_CACHE` naming a
scratch directory, the tree's executable wrote `<dir>/engine_water_tests/10de-2b85-9b460000.bin`,
15.8 MB for the one case, and the copy at another path loaded it and made
`visibility_resolve_rt_water_terrain` **from the cache** by the driver's own word (`from_cache=true`,
78.5 ms), where without the variable every creation says `from_cache=false`. A file a test
executable's suite fills is of the order of the driver's family for it, tens of megabytes; a
device that grew it writes it whole, so the first suite of a run writes each executable's file a few
times and the later suites, which grow nothing, read it.

## The gate's lines

`tools/gate.ps1` sets the variable for every suite it starts and removes the directory with its
other scratch (the coordinator's lines, at the join of batch 83):

```powershell
# before wave 1 (after the builds):
$pipelines = Join-Path $Logs "$Batch-pipeline-cache"
[Environment]::SetEnvironmentVariable('ENGINE_TEST_PIPELINE_CACHE', $pipelines)
# after the weaker card's wave:
[Environment]::SetEnvironmentVariable('ENGINE_TEST_PIPELINE_CACHE', $null)
Remove-Item -LiteralPath $pipelines -Recurse -Force -ErrorAction SilentlyContinue
```

`$Logs` is outside the gate's worktree and absolute; a relative directory is refused by the main
(the run then keeps no cache, as before). The Linux containers have no driver and need nothing; the
GPU server's leg can set the same variable in its own run.
