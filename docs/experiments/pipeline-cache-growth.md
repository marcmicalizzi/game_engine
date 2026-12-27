# What makes the forest's pipeline-cache file so large (T305, read and counted, 2026-12-27)

engine-view keeps one pipeline-cache file a device and driver under a scene's derived data
([gfx](../subsystems/gfx.md#the-pipeline-cache)). The forest's was about 119 MB when T272 was
written, 459 MB on 2026-12-05 and **1,287,332,368 bytes on 2026-12-26**. This page says what grew it
and whether a write can shrink it. **It is reading and counting only**: no device was opened, nothing
was built, changed or timed for it, and the file was looked at by name and size alone, since an
entry's bytes are the driver's.

## The answer

- **The material resolve grew it, in the runs that kept a log.** Each new specialisation of the
  forest's resolve adds 9 to 13 MB; every other pipeline the load makes adds about 0.15 MB. By that
  estimate 43 resolves are about 94% of what those runs added. **About 55% of the whole growth is
  from runs with no kept log**, and that they grew it the same way is assumed.
- **Almost none of the file is what the newest build asks for**: by the estimate below, 20 to 25 MB of
  1,287 for one load of the forest at one setting, about 2%.
- **A write cannot drop the rest.** Vulkan gives a pipeline cache no way to list its entries or remove
  one, so nothing in the file can be told live from dead.
- **What can work is not to put them in one file**: a file a list (R381, built, off) with the lists
  nothing opens any more removed (R447, open).

## What was read

The code that reads and writes the file, and the logs of 172 loads of the forest kept under
`game_engine_local\`, 2026-11-23 to 2026-12-26, all on one RTX 5090 and one driver, so all on this one
file. A log says the file's size when the device opened it, its size when the process wrote it, and,
from 2026-11-28, one line a pipeline: its module, the module's SPIR-V bytes, how long the creation
took and whether the driver found it in the file (`from_cache`, the driver's own word).

These loads were kept to time the forest after each merge and for one evening's experiment (below).
They are not every run that touched the file.

## What the code does with an entry

- A device opens the whole file into its one cache, and checks its header and nothing else.
- As it ends, a device whose cache grew (`Device::save_pipeline_cache`) merges the published file into
  its own (`merge_published_pipeline_cache`, over `vkMergePipelineCaches`), so that two processes do
  not lose each other's work, and writes the union, whole as the driver gives it
  (`Device::pipeline_cache_data`, over `vkGetPipelineCacheData`). **Nothing drops an entry.**
- One file serves every scene, setting and build under that root, and engine-view, engine-host and
  engine-editor alike. A shader that changes, a setting that specialises one, a new device-made table:
  each is new entries beside the old ones, for good.
- A new driver starts a new file and leaves the old one: 177,681,988 bytes of 2026-11-17 still lie
  beside this one.

**Part files are not the cause**, which the row asked. They are written only in a test run's
directory, and none lay in this directory or in the others looked at.

## What grew it

| | bytes |
|---|---:|
| the file at the first kept load, 2026-11-23 | 145,403,385 |
| added by the 52 kept loads that wrote it | 519,374,429 |
| added by runs with no log kept (the difference) | 622,554,554 |
| the file after the last, 2026-12-26 | 1,287,332,368 |

So **about 55% of the growth has no log**: walks, flights and other sessions on the same root. What
follows is counted on the 48 writing loads whose logs name each pipeline, 501,831,777 bytes between
them, and is assumed, not shown, to hold for the rest.

**One resolve costs about sixty of anything else.**

| runs that missed | runs | misses | added |
|---|---:|---:|---|
| the forest's resolve and nothing else | 25 | 1 each | 9.26 to 12.56 MB each |
| other pipelines and no resolve, 2026-12-05 to 12-07 | 3 | 72 | 10.54 MB, 0.15 MB each |
| one other pipeline, 2026-12-10 and 12-13 | 2 | 1 each | 0.06 and 0.03 MB |

At those sizes the 195 other misses of the 48 loads come to about 29 MB and their 43 resolves to about
473 MB, 11 MB each, about 94% of the 502 MB. **This is an estimate**: the runs that missed both are
split by the 0.15 MB of the runs that missed no resolve. The resolve's module is 5.5 to 8.6 MB of
SPIR-V over these weeks, and an entry is larger than its module every time.

**An experiment is as heavy as a month of merges.** On the evening of 2026-12-10 a series of flights
switched the resolve's terms off one at a time (`renderer.resolve.diagnose`). It is a specialisation
constant, so 23 values of it over one unchanged module, 6,782,888 bytes, made 23 resolves and
**221,580,993 bytes**, 9.26 to 10.33 MB each, for one evening's use. The 20 other loads that met a new
resolve, nearly all because the build had changed, added 10.3 to 18.8 MB each, with whatever else had
changed.

## How much of it is still asked for

The kept loads made 304 different pipelines, told apart by module, entry point and SPIR-V size, 29 of
them the forest's resolve. That is a floor: two builds of a module can have the same size, and the
23 values above count once. The newest load, of 2026-12-26, asks for 60 of the 304, and one resolve.

At the sizes above, one resolve and 64 others are 20 to 25 MB. **This is an estimate**, and of one load
at one setting: the same build under another raster mode, in a window, or in the editor asks for more,
and how much more was not counted.

## What it costs

Read from the same logs, whose runs did not record what else the machine was doing: upper bounds, and
in the installed release build.

**At the start**, from the adapters' line to the cache's, which includes making the device's instance:

| file, MB | runs | median, ms | least, ms |
|---|---:|---:|---:|
| under 200 | 13 | 359 | 259 |
| 200 to 400 | 27 | 473 | 316 |
| 400 to 600 | 38 | 606 | 467 |
| 600 to 800 | 21 | 707 | 634 |
| 800 to 1,000 | 26 | 812 | 757 |
| 1,000 to 1,200 | 22 | 1,045 | 965 |
| 1,200 and over | 25 | 1,101 | 1,036 |

About 0.7 s of every start is the file's size, and it is paid whether or not anything in it is used.

**At the end**, only in a run that made something new: over 1 GB, 12 runs, the merge 0.87 to 4.74 s
(median 0.96) and the write 1.01 to 1.67 s (median 1.14). Such a run writes the whole file again, so
one new pipeline costs the drive 1.29 GB.

**What the file saves is far more**: in the 20 loads above, 19 took 5 to 7 minutes making what they
missed, nearly all of it the resolve; the evening's, with terms taken out, took 37 s to 5 minutes. The
twentieth (2026-12-02) took 1.2 s, presumably because the driver's own cache had it. So an entry dropped by mistake can cost minutes, and a rule for dropping has to err towards
keeping.

## Can a write drop what no build asks for?

**Not from this file.** A cache can be made from bytes (`vkCreatePipelineCache`), merged into another
(`vkMergePipelineCaches`) and read back as bytes (`vkGetPipelineCacheData`), which is all that
`Device::save_pipeline_cache` has to write with; nothing names or removes an entry. Three ways round
it, none built or measured here:

| way | what it costs |
|---|---|
| Write only what this run asked for, by making its pipelines again against an empty cache | A compile each, minutes for the resolve unless the driver's own cache answers. It also drops what every other setting, scene and build on the root still wants |
| Start the file over past a size | Every setting in use pays its compile once more, at a moment nobody chose |
| A file a list, unused lists removed by last use and a ceiling (R381, R447) | A pipeline two lists share is stored in both: about 0.15 MB each for all but the resolve. A second build's lists are other files, so its first launch loses nothing |

**The third is the one to finish.** It reads only the open list's file, and a stale resolve leaves with
its list. The evening's 23 specialisations would be 23 files, each removable. R381 stays off until R447
gives it the rule for removing, and that rule is the part this page makes urgent: without it the same
bytes grow in a folder instead of a file.

Until then the file may be deleted by hand, while nothing has it open. That is safe for the picture and
costs the next load of each setting its compiles.

## Owed

- Start and end in `msvc-release` on a quiet machine, with this file and with a fresh one: the tables
  above mix hours, builds and loads.
- The size of a fresh file after one load of the forest, which would replace the 20 to 25 MB estimate.
- What the settings in daily use ask for together. T417's record of requests lists a run's pipelines by
  key, so a few runs with `ENGINE_PIPELINE_RECORD` set would count it.
- Whether the driver's own cache answers for an entry gone from this file, and for how long.
