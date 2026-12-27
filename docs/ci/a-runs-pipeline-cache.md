# A run's one pipeline cache

Roadmap T269 (batch 83, 2026-12-02). A gate starts three Windows suites in its first wave and a
fourth in its second, and every suite's water tests compile the water resolve's pipelines in the
case that first draws with them: in gate b82 the traced resolve with terrain took the card 275 s in
`msvc-no-ecs` and 286 s in `msvc-debug`, its siblings 88 to 94 s each, about 560 s a suite
([what to run](what-to-run.md#parts-dealt-by-cost), T268). The same SPIR-V, the same card, the
same driver, compiled once a suite. (Those seconds are T268's, read from the gate's logs; where a
figure is a case's duration it includes the case's wait for the GPU lock, below, and is an upper
bound on the compile.) This page says why the driver's own cache did not answer the second suite,
what the engine does about it, and what has to be measured before a gate turns it on.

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
  The profile is a device made with fewer features and extensions on the same physical device, so
  its `pipelineCacheUUID` is the same: the engine adds no key of its own past the header and the
  file's name, and what keeps one profile's pipeline from being handed to the other is the driver's
  key over the create call (the SPIR-V, its specialization and the state, which differ between the
  vertex path and the mesh path anyway) and over whatever of the device its code depends on, which
  is the driver's to get right for any two devices of one physical device.
- **`ENGINE_PIPELINE_CACHE` as an absolute path wins in every binary**, not only under a test:
  engine-view with `--no-cache`, a `render.load` with `cache: false` and a host with no root all
  keep their cache there, since a test's children are started every way. Unset, or `0`, or a
  relative path, every binary does exactly what it did before T269, so a packaged test zip (whose
  `run-tests.cmd` sets neither variable) or a packaged game behaves as before. Only the directory
  named is written (the file, its temporary copy, and the sweep of a crash's temporary copies older
  than ten minutes); one that does not exist is made, and one that cannot be made or written is a
  write lost and a warning, never a failure.
- **The GPU lock orders the writes.** A test's device holds the machine's GPU lock from just before
  it is created to just after it is destroyed, and writes its cache inside that hold, so the devices
  of two test processes never overlap and the next suite's device loads what the last one wrote. Two
  devices can still overlap inside one process tree (a case's own two devices, a test and the host it
  started), so **a write first merges the file as it stands** into the device's cache
  (`vkMergePipelineCaches`), and a device that loaded before another's write keeps the other's
  pipelines rather than dropping them with the file it read. The write itself is the cache's as
  before: a temporary file renamed over the target, so a reader sees the old file or the new, and a
  refused rename is a write lost, never a file torn. On Windows a reader holds the file open without
  delete sharing, so a rename over it is refused while another process reads it; `write_file_atomic`
  tries again for about 200 ms and then gives up, the device's end ignores the result and a host's
  writer warns once: a lost update, which is all a neighbour's read can cost a test. A file it cannot
  read, one shorter than a header, another card's or driver's, or one the driver refuses is not
  handed on (at the open
  the device starts empty, at the merge it writes its own); a torn file cannot be published, since
  only a rename publishes one. A device's end that writes holds about three times the file in
  memory for a moment: the file read for the merge, the driver's copy of it and the data read back.
  **Since T272 this bullet is the options' directory's alone**: in a run's directory a device's end
  keeps its cache in the process and the file is written as the process ends, after its devices and
  their holds are gone, so nothing orders two processes' writes there; the file's stamp and the part
  files below stand in for the order ("Written once a process").
- **Only the device's end merges.** engine-host's writer during a session
  (`RenderHost::save_pipeline_cache`, a thread of its own) writes the driver's bytes as they are, as
  before: `vkMergePipelineCaches` needs the destination cache held by one thread, and the host's
  calls go on making pipelines through that cache while its writer runs. That is sound as a cache
  and a hole only as a lost update: a host's write in a session can drop what another process
  published since the host loaded, until that process writes again; the host's own device end
  merges as every device's does. engine-view writes only at its device's end, after its frame loop
  has returned, so the merge (reading and merging its file, about 119 MB on the forest) is outside
  every frame and outside `engine_view.frame_loop`'s count. What that merge costs is measured below
  ("What the ends cost", T292), and the device's log says it for every end (`ms` on the merge's
  line and on `pipeline cache written`).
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
78.5 ms), where without the variable every creation says `from_cache=false`. That is one case;
no whole suite has run under a run's cache.

**How much a run would write, the estimate before T272 measured it** (kept for the reasoning; the
measurement is the next section's). No test executable
shares a device between its cases: every case that draws opens its own (`gfx_test::open_device`, a
case's `Gpu`), loads the whole file at its creation, and at its end, if it made a pipeline the file
did not hold, reads the file again for the merge and writes it whole. So a first suite rewrites an
executable's file once for every case that adds a pipeline, each time at its size then: about the
number of such cases times half the file's final size, quadratic in the cases that add pipelines.
For the water tests (151 cases, 15.8 MB after the one case above, the final size not measured; if
it is 50 to 200 MB and 20 to 60 cases add to it) that is of the order of 0.5 to 6 GB written by one
executable in a first suite, and the reads at every case's creation 10 to 30 GB, mostly from the
system's file cache. The other executables with device cases are likely to hold less each (not
measured); a gate's first suite would write of the order of gigabytes, and the later suites only what they add
(`msvc-no-ecs`'s variants, the weaker card's). Writing once a process, from one cache the process's
devices share, would make it linear, but it is not a small change (a cache that outlives its
devices, and a merge at the test main's end, which links no `gfx`); T272 measures first.

## Measured under a whole suite

Roadmap T272 (batch 84, the night of 2026-12-03): `tools/dev.ps1 test -Preset msvc-debug -Filter
'^(water|renderer)\.'` with `ENGINE_TEST_PIPELINE_CACHE` naming a new directory, at the tree's base
(`51cec2fdd`), on a machine shared with thirteen other rows' builds and flights, so every second
below is an upper bound and a part's seconds are mostly its wait for the card. What was written and
read is the devices' own log lines (`pipeline cache saved`, `the published file merged`, `pipeline
cache ... bytes=`) summed per part, which count exactly what the mechanism did; the drive's own
counters over the same hour (`tools/disk-writes.ps1`, the physical disks' raw counters) measured the
machine, 161 GB on the system drive in the first run's 80 minutes, nearly all of it other rows'.

**The first run, one part at a time as `dev.ps1` runs without `-Jobs`** (the renderer's fourth part
waited 31 minutes for the card behind other rows' flights and exited 75; it ran once more at once):

| part | devices opened | device ends that wrote | written | merged before a write | read at the opens |
|---|---:|---:|---:|---:|---:|
| renderer.1 | 71 | 22 | 142 MB | 107 MB | 517 MB |
| renderer.2 | 137 | 11 | 194 MB | 178 MB | 2,406 MB |
| renderer.3 | 224 | 15 | 485 MB | 467 MB | 7,833 MB |
| water.1 | 11 | 4 | 85 MB | 56 MB | 166 MB |
| water.2 | 30 | 4 | 149 MB | 138 MB | 1,114 MB |
| water.3 | 32 | 4 | 236 MB | 199 MB | 1,816 MB |

**1.29 GB written in 60 writes to leave 128 MB on disk** (the renderer's file 47 MB, the water's 81 MB
after the first run), ten times the result, and every write a whole file at the size it had reached,
so the sum grows with the square of the cases that add a pipeline, as the estimate said. The reads
were 13.9 GB at the opens and 1.1 GB at the merges, from the system's file cache. A test process's
peak commit was 0.9 to 3.0 GB for the renderer's parts and 1.0 to 1.2 GB for the water's (sampled
every 3 s, so a device's end in a process's last seconds may be missed).

**What the cache was asked, and answered** (the `gfx.pipelines` lines): the first run's creations were
already almost all hits, because a case's device makes the same pipelines its neighbours did and
every device after the first loads them (renderer.3: 15,540 creations, 15,491 from the cache); the
misses took 1.3 to 4.4 s a part, the driver's own cache answering most of them on a machine where
other rows had just compiled the same executables (the traced water resolve with terrain among
them). The heavy resolve modules (`visibility_resolve*`): 295, 766 and 480 creations in the
renderer's first three parts, 278, 750 and 471 from the cache.

**The second run, on the first run's files, the two GPU chains (`-Jobs 2`) as a gate runs them**
(and, as it happened, on the mend below, which `dev.ps1 test` built first; it changes only where a
device's end writes, and with nothing new to write the two are the same): **every heavy resolve
creation of the water's parts from the cache (109 of 109) and 1,937 of 1,947 of the renderer's**,
the ten misses all in `early_pipelines_tests.cpp`, whose five devices hold a cache directory of their
own and start it empty; of every creation, 54,378 of 54,585 from the cache. **Nothing was written to the run's directory**: both
files kept the size and time the first run left (the renderer's 48.6 MB, the water's 81.0 MB; the
directory 129.5 MB). The misses' own time fell from 13.9 s to 2.2 s over the seven parts, the heavy
ones' from 8.8 s to 0.7 s: small, because the driver's cache answered the first run's misses as
well; what the file insures against is the second suite of a gate in which the driver's folder lost
the family, which compiled the traced water resolve for 275 to 523 s (above).

| part | first run, s | second run, s | gate b83 `msvc-debug`, s |
|---|---:|---:|---:|
| renderer.1 | 1,024.7 | 523.8 | 272.1 |
| renderer.2 | 588.5 | 565.4 | 432.6 |
| renderer.3 | 333.1 | 322.6 | 193.3 |
| renderer.4 | 594.6 (rerun; 1,871.1 waiting, exit 75) | 728.7 | 450.0 |
| water.1 | 89.2 | 10.6 | 12.4 |
| water.2 | 633.6 | 257.4 | 222.2 |
| water.3 | 227.3 | 99.7 | 90.7 |

A part's seconds here are its wait for the card more than its work, beside other rows' flights all
night, and say nothing about the cache: what the devices held the card for is the GPU lock's own
log (`ENGINE_GPU_LOCK_LOG`), 1,535 s over 604 devices for the renderer's parts and 253 s over 73 for
the water's in the second run (2.5 and 3.5 s a device), where gate b83's `msvc-debug` suite logged
2,382 s over 982 and 1,158 s over 145 (2.4 and 8.0 s).

## Written once a process

**The bound a gate is held to: what a suite writes to a run's directory is of the order of the
directory's final size, not ten times it and growing with the square of the cases.** The drive's
wear is a cost the owner watches ([what a build writes](what-to-run.md#what-a-build-writes): a warm
slot's build writes about 0.4 GB for a one-line change), and a gate starts four suites and the
weaker card's wave over the same files; at the first run's rate the renderer's and the water's
parts alone would write about as much as a cold build's objects every gate, for a cache that ends
at 128 MB. So T272 changed the mechanism rather than the gate (`pipeline_keep.h`;
[gfx](../subsystems/gfx.md#the-pipeline-cache)):

- **In a run's directory a device's end keeps its cache in the process** instead of writing it: it
  merges what another device of the process kept since it opened (a generation number says whether
  there is any) and the file, if the file's size or time moved since the process last read or merged
  it, and keeps the result. **The next device of the process opens from what was kept**, so after
  the first device a part reads the file no more (the first device's read is kept as well).
- **The file is written once, as the process ends**: the keep is a function-local static, and its
  destructor writes every file the process changed (`flush_pipeline_cache_keep`, which a case calls
  too). A process that ends without its static destructors (a crash, `std::_Exit` on a lost device,
  a kill at a timeout) loses its update, which costs the next run a compile and nothing else.
- **A file another process published after this one's last merge is not overwritten.** A merge
  needs a device and the process's devices are gone, so the process's cache goes to a part file
  beside the file (`<file>.part-<hex>`, the keep's address and the time in microseconds: the address
  tells executables apart, and the time two processes of one executable, which Windows loads at one
  address); the next device to read the file merges every part, and the next process to write the
  file removes the parts it merged. Two parts of one executable at once (the gate's two GPU chains)
  take that path, and so does a write refused because another process held the file open through
  the rename's retries (above), since the one write is now the whole process's and not one case's.
  **What it does not promise** (the independent read of T272): the stamp is compared before the
  write, not held through it, so a publish that lands during this process's own write (a file of
  tens of megabytes, a fraction of a second) is replaced unmerged — a lost update, a later compile;
  each part is a whole process's cache, of the file's size, and nothing bounds how many stand at
  once but a process that merged them winning its write. **A part is its own name and nothing
  after** (T292): the listing used to take every name that began `<file>.part-`, so a part's own
  temporary copy (`<part>.<pid>.<n>.tmp`), another process's write in flight or a killed one's
  remains, was merged past a header check and removed by the next write before its writer renamed
  it, and the sweep of temporary copies left a killed part's copy for ever. Now
  `gfx::pipeline_cache_parts` takes `<file>.part-` and exactly the 27 lower-case hexadecimal digits a
  part is named with (`is_pipeline_cache_part`), so a process removes only parts it merged, which
  were whole when it listed them; and the sweep takes a part's copy by its age as it takes a file's.
  `pipeline cache: a part is its own name, its temporary copy swept by age and never merged` holds
  both without a device, and the keep's case below puts a whole copy in flight beside a part and
  holds that the next device does not merge it and the next write does not remove it.
- **What it holds**: a test process keeps one copy of each file it touched for its life (the
  renderer's 48 MB, the water's 81 MB at the measured size), where a device's end held about three
  times the file for a moment before; outside a run's directory nothing changed, and engine-view,
  engine-host and engine-editor on a derived-data root write at a device's end as they did.
- **Measured** (the same night, `msvc-debug`, after the forest window): `renderer.3` and `water.3`
  on a new directory wrote **one file each, 29.2 MB and 58.5 MB**, where the first run's same parts
  wrote 15 files (485 MB) and 4 (236 MB); 253 of their 256 devices opened from what the process
  kept, 35 device ends kept, and no part file was left. `renderer.3` as the weaker card
  (`ENGINE_GFX_TEST_DEVICE=titanxp`) on the stronger card's file: 168 of 169 devices from the process,
  one write at its end (48.6 to 53.0 MB), 2,952 of 2,981 creations from the cache (162 of 167 heavy).
  `engine_view.frame_loop` twice on the run's directory passed both times, and the `pipeline cache:`
  and `pipeline statistics:` cases of gfx and the two "keeps no pipeline cache" cases passed on both
  tiers, with and without a run's directory. One case failed once, in `renderer.3` on the new
  directory and in no other run of the night: `reflect city: a street of unique facades along a
  walk, frame by frame`, whose control expected holes in the stops' pictures and saw none. That is
  the case's own race, not the cache's: its control walk is the fifth renderer on one device, whose
  pipelines come from that device's live cache whatever the file held, and the same control read
  1,236 holes in the first run (also a new directory) and 21,191 in the second, with 55, 65 and 46
  evictions over the three runs and the same unbuilt counts in each; what moves is which of the
  drawn clusters the 15 slots hold when a stop's frame is drawn. Not mended here (another module's
  case, needing a device), and left to the row for cases that race (T285's ground).
- `pipeline cache: a run's directory is written once a process, a newer file never over` (gfx) holds
  it by counts and the file's presence: three devices in turn find each other's pipelines and no
  file exists until the flush writes one; a device after the flush finds all three in the file; a
  file whose time moved before the flush is left as it was and a part written beside it, which the
  next device merges and the next flush folds and removes. Without the keep's branch at a device's
  end the case fails at its first check of the file (`a device's end wrote the run's file`).

## What the ends cost

Roadmap T292 (batch 85, the night of 2026-12-04, `msvc-debug`, about 01:10 on a machine shared with
other rows' builds: every figure an upper bound). Measured by the case `pipeline cache: measured, a
device end's merge and a process end's write on a file`, which runs only when
`ENGINE_PIPELINE_CACHE_MEASURE` names a cache file of the device's (`doctest::skip` otherwise, so
no suite's run writes its 2.8 GB), on engine-view's own file for the forest, read and never
written: **459 MB** (459,417,592 bytes) on 2026-12-05, where T272 and this row expected about
119 MB; [what grew it](../experiments/pipeline-cache-growth.md) is roadmap T305, mostly the material
resolve's specialisations in the runs that kept a log. The device's log lines say the same for every
end in any run (`ms` on `the published file merged before the write` and on `pipeline cache
written`, `merge_ms` on `kept for the process's end`).

| what | bytes | ms (each run) |
|---|---:|---|
| a process end's write (the file's bytes cut to T272's sizes) | 29 MiB | 46.6, 57.4, 42.5 |
| | 58 MiB | 112.2, 103.4, 142.8 |
| | 81 MiB | 191.8, 120.5, 131.4 |
| a device end in an options directory (engine-view's): the published file merged | 459 MB | 617.6, 601.9 |
| the same end: the file written | 459 MB | 645.4, 642.5 |
| the same end, whole (merge, the driver's data read back, write) | 459 MB | 1,523.7, 1,483.7 |
| a device end in a run's directory, a file published meanwhile merged | 459 MB | 556.8 |
| that process's end writing it once | 459 MB | 611.8 |

So a write runs at about 0.5 to 0.7 GB/s here and a merge at about 0.8 GB/s, both linear in the
file: **a test process's end spends 0.05 to 0.2 s on the files T272's parts wrote**, which is
nothing beside a part's minutes, and a device end that merges (the first device of a process to see
a file another process published) about as long again. **engine-view's end on the forest spends
about 1.5 s on its 459 MB file**, after its frame loop and outside every frame; a run of
engine-views under a test (the end-to-end set) pays it once a process. The drive's own counters over
the case (`tools/disk-writes.ps1`, 150 s at 5 s) read 27 GB written to the system drive by the
machine, other rows' builds, and could not see the test process (a process shorter than its
samples); the case's own count is about 2.8 GB (the nine cut writes, 528 MB, and five whole files:
the two copies in, the two device ends' writes and the process end's).

## A first compile, or a lost one

Roadmap T417 (2026-12-22). A creation of minutes in a gate's log is one of two things: a pipeline
whose shader changed, which somebody has to compile once, or one the driver had and removed ("Why the
driver's cache did not answer"), which the run's cache is for. The log could not say which: the
module's name and size are the same for every specialization of it. On the merge gate of 2026-12-22
the seconds of four engine-view cases had to be inferred against earlier gates, since CTest keeps no
log of a process a test starts.

Two things say it now ([gfx](../subsystems/gfx.md#pipelines-created-in-parallel)):

- **The `key`** of every `pipeline created` line: one hash of the module's bytes, the constants, the
  layout and the state, the same in every process and every run.
- **The record**: every creation of a second or more by any process of a suite, engine-view under a
  test included, is a line of `<...>-holds-pipelines.jsonl`, beside the suite's hold log
  (`<...>-holds.jsonl`) in the gate's logs and kept with it. `pid` and `exe` find the hold it was made
  in, and `start_unix_ms` with `ms` say where in it.

Read a line by its `exe` and `key` together, because the driver keeps its cache by the executable's
name:

| the pair in an earlier record or log, on this driver | what the line is |
|---|---|
| nowhere | a first compile for that executable: a changed module, a new constant, layout or state, or a new case |
| there | a lost one: the driver had compiled it and no longer holds it |
| the key there under another `exe` | a first compile for this one, which a cache shared by content would have answered |

`from_cache` is the engine's cache alone (the run's, when it has one): `false` with a short `ms` is the
driver's own cache answering, and such a line is only in the test's own log, being under a second. So
**a key absent from every record is not proof of a first compile**: the earlier run may have been
answered in milliseconds; look in that run's `LastTest.log` for a test's own creations, and for an
engine-view's there is nothing to look in. A driver's update loses everything at once and is not told
apart here; the driver's version is in the device's log lines.

Nothing about the cache changed with it: which compiles a gate pays is what it was. No gate has been
read this way yet.

## The record of a run's requests

Roadmap T417 (2026-12-27; no gate sets the switch, and no run has been recorded yet). A run's cache
answers a pipeline somebody has compiled. The night a resolve's shader changes nobody has, and the
tests compile it one at a time, each inside its hold of the lock. To compile the night's pipelines
side by side before the suites, a tool has to know what the suites will ask for without running them,
and the suites of the last gate are who knows: `ENGINE_PIPELINE_RECORD=<absolute directory>` has every
process of a run write its requests there ([gfx](../subsystems/gfx.md#pipelines-created-in-parallel),
"The record of requests").

- **A directory, a file a process.** A suite runs several processes at once and Windows refuses the
  second writer of one file, so a shared file loses lines or makes a process wait. `PipelineRecord`
  reads the directory whole.
- **A changed shader keeps its line.** A line names a module, not its bytes, so a record of the last
  gate is made again with this build's modules: the same requests, new keys. The hash it holds checks
  the line against its own key and is never held against the build's module. What a record cannot know
  is a request nobody made before (a new module, a new case); that one compiles in its test as it does
  now, and is in the next record.
- **A new constant keeps the old lines only while its off state sets nothing**, which is how the
  resolve's constants are written (`resolve_specialization`: a constant is set where it differs from
  the module's default). One that is set always, or a switch whose default turns, makes every line of
  its module a request nobody makes any more: the suites then compile as they do now, and what a
  warm-up made of the old lines is wasted.
- **By size, 256 KiB of SPIR-V and up.** In `msvc-debug`'s suite on the merge gate of 2026-12-22 those
  were 23,325 of 72,213 creations and 3,180 of the 3,185 s spent in creations of a second or more; a
  threshold of 512 KiB would have lost 41 s. The size stands in for slowness on that suite's evidence
  alone. What checks it is the record of slow creations of the same run: a `key` there and in no line
  here is a slow compile this record missed.
- **What it leaves out**: a module made past the shader library and never named, whatever its size,
  since a line finds its modules by name. gfx's own tests make such ones, 190 s of the 3,185; among
  the systems, `water_live` and `particles` do. The live water's step is over the size and never took
  a second. Naming each beside its `create_shader_module` would record those over the size.
- **A process stops at 4,096 lines** and marks its file, so a record that was cut says so to whoever
  reads it (`PipelineRecordRead::full`); no suite has been recorded to say how near one comes.
- **Read it back** with `PipelineRecord::read`. A file's last line may be cut short where a process was
  ended; it is counted as refused and the rest is read.

## The gate's lines

**The mechanism landed in batch 83 and the gate's lines in T272's hand-back**: the two runs above
were T272's at the head of batch 84's night, and the cases judged by reading alone were watched in
them:

- `pipeline statistics: the driver's own numbers kept with a creation, behind a switch` (gfx) does
  not hold the switch itself: whether the driver gives a pipeline's executable statistics when it
  found the pipeline in the cache is not known.
- `engine_view.frame_loop`'s second flight: a cache changes where a creation's code comes from, not
  the engine's allocations around it, so no count should move.
- The weaker card's wave on the same file as the device as it is (above).
- The cases that hold the cache's switch themselves, which a run cannot reach: the device cases of
  `pipeline cache:` in gfx (`0` for an off half, `1` with a directory of their own), `early_pipelines_tests.cpp` in the
  renderer, `render: a second host on one derived-data root makes its resolve from the cache`, and
  the two "keeps no pipeline cache" cases of engine-view and engine-cli, which hold the value the
  main gives a run with no directory.
- **A case that bounds what a load reads holds the cache off** (`0`) for the program it starts: the
  run's file is read in that program's device stage and counts as the load's own reads (T292,
  2026-12-25: `engine-view: a load reads the scene's file once, with a live domain or without`).

**They are written, behind `tools/gate.ps1 -PipelineCache`, off by default** (T292, 2026-12-22; flown
twice on 2026-12-25, [below](#flown-twice)). `Start-DevTest` sets `ENGINE_TEST_PIPELINE_CACHE` beside
the GPU lock's log, so every suite, second look and the weaker card's wave names one directory,
`<Logs>/<Batch>-pipeline-cache`;
`-PipelineCacheFrom <dir>` lets a follow-up go on in the first gate's; and the verdict records the
directory's bytes, its cache files and the part files left ([the gate](gate.md#one-pipeline-cache-for-the-gate-off-by-default)).
T272 had proposed a second line that removes the directory after the last wave. The gate has none: a
follow-up wants what the first gate compiled, so the coordinator removes it after the merge.

`-Logs` is outside the gate's worktree and absolute; a relative directory is refused by the main
(the run then keeps no cache, as before). The Linux containers have no driver and need nothing; the
GPU server's leg cannot be given the variable yet, since `tools/remote-build.ps1` passes the server's
ctest nothing of the caller's environment (T302).

### What asks for them

On T272's own numbers the lines save a gate seconds while the driver's folder still holds the family
(the misses' time 13.9 s against 2.2 s over seven parts). The merge gate of 2026-12-22, a night whose
rows had changed the resolve's shaders, and its follow-up a few hours later were read from their kept
logs, and there the driver's folder did not hold it. **Measured** is read or summed from a log;
**inferred** is a difference between two runs, because CTest does not keep the logs of the
`engine-view` processes a test starts.

| what | seconds | how known |
|---|---:|---|
| `msvc-debug`'s suite, the card held | 8,029 | measured (the lock's log) |
| of it, the driver compiling | about 3,680 | 2,848 measured in the test executables' own `gfx.pipelines` lines; about 834 inferred for four `engine-view` cases against earlier gates |
| the second wave, the card held | 4,175 | measured |
| of it, the driver compiling | about 1,100 | 75 measured; the rest inferred, about 600 in `msvc-release` and 450 in `msvc-no-ecs` |
| the follow-up gate, creations of a second or more in the renderer's tests | 1,214 | measured |

- **The first suite's seconds are mostly not the cache's to save.** Most of them were first compiles of
  modules the night had changed; a run's directory starts empty, and how many of those seconds it answers
  is not measured. What it is for is the second wave and the follow-up.
- **The follow-up compiled again with no shader changed**: no `.slang` file differs between the two
  commits. Creations of 0.2 s and more in the renderer's tests went from 13 (448 s) to 1,485 (1,817 s)
  in under three hours (measured). That those were the first gate's own pipelines, lost by the driver,
  is what the unchanged shaders say; that night's log lines carry no key that would prove it one by one
  (later ones do, [above](#a-first-compile-or-a-lost-one)).
- **While the driver's file lasts, it works as well as ours would**: the water's tests held the card
  2,455 s in `msvc-debug` and 316 s in `msvc-no-ecs` later the same night (measured).
- One `engine-view` case held the card 409 s in `msvc-debug`, 301 s in `msvc-release` about two and a half
  hours later and 9 s in `msvc-no-ecs` (the holds are measured; which case each belongs to is inferred, by
  fitting the cases' durations to the holds). That the driver dropped the file between the first two is the
  likely reading and not a measured one: nobody watched its folder.

So the switch is expected to take the second wave's slow creations from about 1,100 s, most of them
inferred, to near zero, and most of the follow-up's 1,214 s when it continues in the first gate's
directory. Neither has been seen: the two flights below do not show it.

### Flown twice

On 2026-12-25 the switch was flown on two follow-up gates, one after the other, each reaching the
renderer's ten parts and one part of the viewer's tests. The ten parts in `msvc-debug`, elapsed seconds
with the waits for the GPU lock in them:

| flight | the directory at the start | the renderer's parts 1 to 10, s |
|---|---|---|
| first | empty | 369, 461, 445, 83, 207, 220, 284, 826, 246, 370 |
| second | the first's (`-PipelineCacheFrom`) | 345, 326, 638, 105, 201, 216, 275, 661, 182, 361 |

- **The first left 231,798,610 bytes** in five cache files and one part file: the renderer's tests
  132.8 MB, the viewer's 65.7 MB, engine-cli 9.6 MB, the editor and the host 7.5 MB each. One case failed
  by the switch: the viewer's read-once case counted the cache's 61.5 MB against its bound of 32 MiB. It
  now holds the cache off for its load (above).
- **The second left 607,219,952 bytes** in eight files; the weaker card's suite keeps files of its own. It
  was green, its first wave 44 min 26 s and its second 43 min 16 s.
- **What the cache buys is not shown.** The one gate flown without it on the same tree dealt the renderer
  as seven parts, not ten: four of them took 626, 741, 992 and 1,970 s and one timed out at 2,400 s. So
  the split into ten and the cache are not told apart, and the second flight, which began with the first's
  files, was no faster than the first. A pair on one tree with the same parts, with the switch and
  without, is still owed.

Other work shared the machine during both flights and no state of it was recorded beyond the gate's own,
so none of these seconds is a lower bound.

### What a whole gate flown with them has to say

No whole gate has flown with the switch: both flights were follow-ups with the reach above. A whole gate's
first wave is three presets' suites at once with `msvc-debug` and `msvc-no-ecs` sharing every executable's
file, which is where processes race for the file and part files stand. Four things are read from that
gate's own logs and verdict:

- the slow creations of the second wave (`gfx.pipelines` lines of a second or more, and the holds of the
  `engine-view` cases above), and whether a second suite still compiled a heavy resolve module;
- the directory's bytes and the part files left, in the verdict;
- **the weaker card's set, for a failure the same tests did not have as the card itself**. It reads the file
  the full card's devices wrote, and nothing of ours keys that file by the profile: only the driver's own
  key does. That key missed a device's difference once, the opacity micromaps' extension (R120b,
  `micromap_key` in `domain/gfx/src/device.cpp`, which now makes that one difference part of the key), in
  the driver's own disk cache, which the two profiles of one executable share today as well;
- **the bytes written, `engine_view`'s above all**. "Written once a process" bounds a part that opens
  hundreds of devices in one process, which is what T272 measured. An end-to-end case starts an
  `engine-view` process of its own, and each that made a pipeline the file lacked writes the whole file as
  it ends, so a first suite's writes there can still grow with the square of such cases, and each process
  reads the file as it opens its device, inside its hold of the card. Nobody has measured either;
  `tools/disk-writes.ps1` over the first wave does the first.
