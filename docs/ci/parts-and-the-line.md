# A part's work budget, and the line at the card

What a parted test's part may cost by the cost table, how the table is kept from going stale and
made of work rather than waits, which line the gate's suites stand in for the card, why a run with
no driver stands in none, and why a suite starts its card tests first (roadmap T250, T273, T283,
T286, T394, T398, T399). How the parts are dealt is
[what to run](what-to-run.md#parts-dealt-by-cost); the gate is [the gate script](gate.md).

## The work budget, refused at the configure

A test that can wait for the GPU lock has `ENGINE_TEST_WORK_TIMEOUT_S` of work (600 s on every
preset but the GPU server's) on top of `ENGINE_TEST_GPU_LOCK_WAIT_S` of queue
(`cmake/EngineTesting.cmake`). **A part the table says is past its work is refused by the configure**
(`engine_check_part_budget`, `cmake/EngineTestDeal.cmake`, called by `_engine_test_parts`): the
message names the part, its seconds by the table, and the smallest count of parts whose deal fits,
found by dealing again one part more at a time, or says that no count fits because one file alone
is past it. Gate b80's first red was this, found late: `renderer.1` held the card 610 s by a table
34 files short (T249) and timed out behind the line for it. `tools.test_costs` holds the call
itself (T283): it configures a scratch tree with no language and no driver whose one parted test is
registered the way `engine_module_tests` registers one, over a table that puts a part at 650 s, and
the configure stops with `r.2 is 650 s by the cost table, past the 600 s of work a part has; PARTS 3
fits it ...: raise its PARTS, or refresh cmake/test-costs.txt if the table is stale`; at `PARTS 3`
the same tree configures.

**An end-to-end test's parts are not held to it, yet.** Their children (engine-view, engine-host)
take the GPU lock in processes of their own and print their waits there, out of the test's log, so
until batch 84 an end-to-end row was work and line together: gate b82's `msvc-debug` rows gave
`engine_view` 6,815 s over four parts where the same parts took 285 to 516 s each alone in
`msvc-release`'s wave. The rows are now written net of those waits (below), but the exemption stays
until a few gates' rows show it holds (roadmap T290). A module test's own process prints its waits
(`gpu-lock: taken after N s`) and the tool takes them off, so its rows are work. The same refusal
runs in `tools/test-costs.ps1 -Predict -Budget <s>` (exit 3 and an `OVER` line), which is how a new
table is checked before it is committed.

At the base of batch 83 the table deals `renderer` 599, 599, 599 and 598 s (one second inside),
`water` 407, 249 and 249, `gfx` 145 and 145. By the table of 2026-12-21 (T386): `renderer` in five
451, 451, 451, 450 and 450 s, `flora` in three 353, 353 and 352, `gfx` 152 and 152, `water` in four
479, 478, 478 and 478, and the end-to-end suites, which are not held to it, `engine_view` 546, 546,
545 and 545 and `engine_content` 238, 239 and 238. `engine_view` was the nearest the line, 54 s
under; in eight parts it is 314 s at the most by the same table
([the viewer in eight parts](#the-viewer-in-eight-parts-t399)). By the table of 2026-12-22 (T416):
`renderer` in seven, 492 s six times and 491, `water` in five 453, 432, 432, 431 and 431, `gfx` 239
and 239, and the rest as they were. By the renderer's rows of 2026-12-25 (T476): `renderer` in ten,
546 s five times and 545 five times.

## The water suite in four parts (T386)

The step after the merge of 2026-12-21 refused the table it had written: `water.1 is 638 s by the
cost table, past the 600 s of work a part has; PARTS 4 fits it (its largest part 479 s)`. All three
parts were past it (638, 638 and 637 s), so main kept the older rows until this row raised the
`PARTS` and took the refused table in the same commit, byte for byte.

**What grew was the driver's compiles and not the cases.** That night's rows changed the water
resolve's shaders, so the merge's gate met them with nothing in the driver's cache. By the
`gfx.pipelines` lines of its `msvc-debug` log, creating pipelines covered 370, 118 and 1,040 s of
the three parts' 388, 333 and 1,373 s (`Test time`, waits included; creations side by side on
several threads counted once): the traced resolve with terrain 307 s, the traced stochastic one 115,
the traced one about 105 s three times over in `water.1` alone. The rows before it, most of them the
gate of 2026-12-18's, whose driver had met the shaders (9 s for `resolve_class_water_tests.cpp`,
which now has 324), sum to 655 s; these sum to 1,913.

**What four parts do not promise.** The table is written again after every green gate, and a gate
that finds the pipelines in the driver's cache will write small rows again, by which the files are
dealt otherwise. Dealt over four by the older, warm rows, this gate's seconds would have been 388,
253, 548 and 724 s: a part past its 600 s on the first cold gate after a warm one. It would not have
failed there (a part's `TIMEOUT` is work plus queue, 2,400 s, and the old deal's `water.3` passed
with 1,373 s), but it holds the card longer than the deal planned. Dealing by a cold column is
roadmap T329.

## The renderer's suite in seven parts, the water's in five (T416)

The step after the merge of 2026-12-22 refused its table too: `renderer.1 is 689 s by the cost
table, past the 600 s of work a part has; PARTS 6 fits it (its largest part 574 s)`. That gate
followed a mend, so it wrote only the rows of the suites it ran whole, `renderer` and `gfx`: the
renderer's sum to 3,443 s where the table held 2,269, ten files up by 30 s or more and 1,307 s
between them (`shadow_caster_tests.cpp` 8 to 402 s, `shadow_map_tests.cpp` 27 to 271,
`sun_region_tests.cpp` 4 to 231, gfx's `water_shading_tests.cpp` 2 to 150).

**It is the driver's compiles again, and in one part.** In that gate's `msvc-debug` log the `ms=` of
`renderer.2`'s `gfx.pipelines` lines sum to 1,698 s of the part's 1,824 s (`Test time`; creations
side by side on several threads are each counted in that sum, so it is an upper bound), against 26,
176, 82 and 208 s in the other four parts. The night's rows had changed the resolve's shaders, and
the first file of a part to ask for a pipeline pays for it: the swing the water suite showed the day
before, and as little a property of the cases.

**Why seven and not the six the refusal names.** Six parts are 574 s each by this table, 26 s inside
the line, so a row that adds one test file of half a minute would have its configure refused. Seven
are 492 s. The water suite is raised with it for the same reason and with no refusal: its rows are
unchanged at 2,179 s (four of them estimates for files not yet measured, 200, 183, 8 and 3 s), four
parts of 545 s, and five are 453, 432, 432, 431 and 431 s, where the 453 s is one file,
`reflect_scene_tests.cpp`, which no count of parts divides. What this does not hold is what four
parts did not: a deal from one gate's rows read by the next gate's cache (T329).

## The renderer's suite in ten parts (T476)

In the merge gate of 2026-12-25 `renderer.3` of `msvc-debug` ended at its `TIMEOUT`, 2,400 s. No
assertion had failed, and it had made a pipeline 3 s before the end. By that run's logs:

| `renderer.3`, 20 files | seconds |
|---|---:|
| waiting for the card, 77 holds | 566 |
| the driver compiling (creations of 50 ms or more, overlaps counted once) | 1,374 |
| of that, keys the same process had already made | 1,278 |
| the rest: loading, drawing, reading back | about 460 |

**The repeats grew it, and not slower cases.** The driver's cache stopped answering inside one
process, 5,953 times. The two merge gates before had no repeat in this part; the one of the night of
2026-12-24 had them in `renderer.2`, 1,158 s, and 641 of those are in the 935 s it gave
`gi_cache_tests.cpp`, which is 321 s in the gate before and 339 in the one after. That answers T476's
first question. Why the cache stops is not known.

**The deal was stale as well.** Its rows were two merges old: `sward_steps_tests.cpp` stood at 200 s
where the tool now reads 520, `light_reach_tests.cpp` had no row and is 327, and the seven parts did
4,915 s of work, one of them cut short, against 3,070 in the table.

**What changed.** The rows are written from the `msvc-debug` logs of the merge gates of 2026-12-24
(morning) and 2026-12-25, the larger a file: the later run was cut, so on its own it would lose
`world_translation_tests.cpp` and count 12 of `untraced_tests.cpp`'s 17 cases. The night's is left
out, since 935 s fits no part. Fifteen other files of that gate also stand 5 s or more over their rows
(`instance_tint_tests.cpp` 167 against 15, `terrain_tiles_gpu_tests.cpp` 246 against 113); with them in,
and `gi_cache_tests.cpp` at 339, ten parts would be 615 s and eleven 559. By the rows as written nine parts are 607 s and ten are 546. No file was split,
no case changed and no limit moved. The nine cases with no debug result (five of `untraced_tests.cpp`,
all four of `world_translation_tests.cpp`) are the next gate's to run.

**What ten parts do not promise.** On a night of repeats a part can still run far past its 600 s, or
time out as this one did, and the step after the gate can still refuse the table. A run's own pipeline
cache (T292) is what is meant to answer that, not more parts; by 2026-12-25 no gate had flown it.

## The bounce cache's file, split (T476)

Split 2026-12-27, for the night of repeats above: a file is never dealt across parts, so the 935 s of
that night fitted no number of them. `gi_cache_tests.cpp`'s 24 cases stand in three files, and no
case's body, name or tolerance changed:

| file | cases | what they are |
|---|---:|---|
| `gi_cache_tests.cpp` | 15 | the bounce against the reference, its levers and terms, the sample pass's place, the volume round the eye, what a read counts |
| `gi_cache_grain_tests.cpp` | 4 | the box's plain wall at 512 × 512: its grain with cosine rays and with the guide, a moved light, a dark wall |
| `gi_cache_fill_tests.cpp` | 5 | what a viewer may see of the cache filling: a turn, the stand of trees, the load and the cut |

**By subject, with the dear cases apart.** Of the four cases that grew on that night, the three that
draw many settings (101, 70 and 42 s) stay under the old name and the moved light (184 s) is with the
wall it is drawn on. What more than one of the files needs is in `gi_cache_rig.h` beside them: the
glTF writer and its meshes, the tunable set for a scope, the device, the scene with its renderer, and
the box. What one file alone uses stays in it.

**The table holds three estimates.** The one row, 313 s, had been measured over all 24 cases. It is now
242 s for the grain file, 52 for the fill file and 25 for `gi_cache_tests.cpp`, written by hand: each is
the sum of its cases' own seconds in one night's `msvc-debug` suite (2026-12-26), marked an estimate
and to be measured on a card, since no device case has run there since the split. They could not wait
for the next merge's seconds: a file with no row counts 0 s, so the deal put the grain file on a part
already at 399 s, 641 s by these figures, and the configure cannot refuse what it cannot see. With the
rows the ten parts are 399 to 403 s.

**On a night of repeats each file fits a part.** By the kept log of the night that gave the 935 s, the
fifteen cases took 499 s, the four 480 and the five 174, waits for the card included, so upper bounds,
and each under a part's 600 s. That is by file: a part that holds one of them beside others can still pass it.

## The water's three long files, split (T454)

The gate of 2026-12-23 gave `resolve_class_water_tests.cpp` 741 s in `msvc-debug`, more than a part's
600 s of work in one file, which no count of parts divides; the gate before had given it 9 s. The
gate of 2026-12-24 gave it 544 s, and beside it `refract_scene_tests.cpp` 511 and
`reflect_scene_tests.cpp` 437. The cases' own seconds in the kept logs of three gates' `msvc-debug`
suites, by the date each was merged (a dash where the case was not yet written):

| case, or cases | 12-23, 08:45 | 12-23, 22:21 | 12-24 |
|---|---|---|---|
| resolve classes: the basin | 22 | 186 | 100 |
| resolve classes: under the water (W370) | 2.8 | 298 | 218 |
| resolve sweep: the water tier's parts | 3 | 137 | 116 |
| resolve: the reflection's shortcut | 6 | 117 | 98 |
| refraction: bare ground | 2 | 135 | 106 |
| refraction: the live body's shallow water | 240 | 129 | 105 |
| the eye: under a closed body | 5 | 82 | 55 |
| the eye: the medium's switch | 7 | 151 | 120 |
| the vertex colours of a bed (R244) | – | 159 | 107 |
| reflection: the bank of sand | 2 | 331 | 305 |

A case's clock holds its wait for the card, which the table's rows do not: the first column's rows
are 9, 41 and 34 s for the three files, so its 240 is a wait, while the last column's cases add up to
its rows.

**What grew is new cases that each compile their own pipelines, met by a cache with none of them.**
W370's case landed on 2026-12-22 and cost 2.8 s in the next gate, whose driver had met its pipelines
already; the rows after changed the water's shaders, and the same case was 298 s.
The medium is a specialization constant, so under the water the one draw, the split, a pipeline a
class and the classes' own modules are all compiled again and no other case shares them. No scene is
loaded twice to any cost that shows: with the cache warm the whole file is seconds.

**So the files are split by the pipelines they compile, and no case is changed.** Eight files hold
the 31 cases three held:

- `resolve_class_water_tests.cpp` keeps the basin and the wet ground's two counts (113 s by the last
  column); `resolve_class_under_water_tests.cpp` is W370's case (218); `resolve_sweep_water_tests.cpp`
  the sweep's words and the shortcut, its long form with it (214).
- `refract_scene_tests.cpp` keeps the refraction (223); `water_eye_scene_tests.cpp` is the eye under
  the water (181); `vertex_colour_bed_tests.cpp` the coloured bed (107).
- `reflect_scene_tests.cpp` keeps the box, the mirrored volume, the bounce and the foliage cards
  (132); `reflect_bank_tests.cpp` is the bank of sand (305).

What cases share is a header beside them (`resolve_class_water.h`, `refract_shot.h`,
`reflect_bank.h`). Split so, a file is under half a part's work but one: **the bank of sand is one
compile**, the traced water module with the ground's layers, 305 and 331 s cold, which no split of a
file divides. By the last column the suite is 2,658 s, 532 a part in five parts and under the 600.
By the column before it the same files are at most 331 s. The rows in `cmake/test-costs.txt` for the
eight files are these sums and not a run of the files, marked so until a gate writes them.

**Six parts, since the same day.** R344's file came beside them with an estimate of 200 s, and W387's
`channel_flume_tests.cpp` with one of 2: the rows are then 2,861 s and five parts 573 s at the most,
27 under the line. Ten of the rows are estimates, so one of them measured a little higher would have
its configure refused, on the commit that writes the table after a green gate. Six parts are 477 s
five times and 476.

## The viewer in eight parts (T399)

`engine_view`'s end-to-end tests are `engine_view.1` to `engine_view.8` since 2026-12-22, four parts
before that (T77). `engine_view.frame_loop` stays a test of its own. No case changed.

**Why: a part's time off the card has one budget, and four parts ran out of it.** A test whose time
off the card reaches the lock's 1,800 s exits 75, and the gate runs the whole part again, alone,
after the wave. In five merge gates run from 2026-12-18 to 2026-12-21 that happened eight times, two
in each gate but the first, and always to an `engine_view` part. Seconds, from the gates' kept logs
and holds (the wait is the logged one, which leaves out the wait the part gave up in):

| gate | part | preset | `Test time` | card held | waited | second look, alone |
|---|---|---|---:|---:|---:|---:|
| 2026-12-19 | `engine_view.4` | `msvc-no-ecs` | 1,801 | 213 | 1,469 | 865 |
| 2026-12-19 | `engine_view.3` | `msvc-release` | 1,822 | 149 | 1,349 | 676 |
| 2026-12-20 | `engine_view.2` | `msvc-debug` | 1,801 | 290 | 1,365 | 707 |
| 2026-12-20 | `engine_view.3` | `msvc-release` | 1,805 | 192 | 1,126 | 694 |
| 2026-12-21, first | `engine_view.3` | `msvc-release` | 1,890 | 191 | 1,230 | 688 |
| 2026-12-21, first | `engine_view.4` | `msvc-no-ecs` | 1,800 | 524 | 1,120 | 862 |
| 2026-12-21, second | `engine_view.3` | `msvc-debug` | 1,805 | 182 | 1,389 | 682 |
| 2026-12-21, second | `engine_view.3` | `msvc-release` | 1,805 | 83 | 1,234 | 712 |

The second looks were 23 to 26 minutes of each of those four gates. A part with half the files has about
half the holds to wait for, each part has the whole budget, and a second look that is still needed
runs half as long. The parts carry the `desktop` label, so one suite runs them one at a time however
many there are: more parts neither lengthen a wave nor shorten it.

**The kept logs dealt over eight.** The waits are not spread evenly over a part's files:
`authored_view_tests.cpp`, alone in `engine_view.1` now, waited 1,173, 1,013 and 732 s in
`msvc-release` on three of those gates. So the check is the logs themselves: each case with its own
wait from the holds logs, a given-up part's missing cases from its second look, dealt over the eight.
In 17 runs (the five gates' `msvc-release`, `msvc-no-ecs` and `msvc-minimal` device runs and the two
`msvc-debug` suites with a give-up) the longest part is 1,736 s, its waits, its work and its time on
the card together, so none would have given up. It keeps each case's wait as it was, and a new order
of tests moves the waits; the next gate's logs say.

**By the table** (61 files, 2,182 s, an even eighth 273 s), the longest part of four was 546 s and
the parts of eight are 314, six of 267 and 266. `authored_view_tests.cpp` is the one
file longer than an eighth, 314 s: the deal puts it first, alone among the measured files, and
shares the rest evenly over the other seven. Splitting it would take 41 s off the longest part and
nothing off a wave.

**The files with no row have nothing to measure.** The deal reads the test target's whole `SOURCES`,
and seventeen of `engine_view`'s have no row: sixteen are the app's own sources compiled into the
tests (`fly_camera.cpp`, `walk.cpp`, `game_runner.cpp` and the like), which hold no case, and the
seventeenth is `frame_loop_tests.cpp`, whose cases are all marked skip and run in
`engine_view.frame_loop`, `engine_view.frame_transfer` (R227) and `engine_view.frame_loop_ceiling`
(W169). They go round the parts and add no work to one.

**What eight parts do not promise.** A file's seconds follow what the driver's cache kept (T329):
`live_water_claim_tests.cpp` was 314, 526 and 199 s in the tables of the gates of 2026-12-17,
2026-12-18 and 2026-12-21. Dealt by one of those tables and read by another's seconds, the longest
part of eight is 370 to 632 s, where the longest of four is 640 to 1,093. The table is
`msvc-debug`'s, and in `msvc-no-ecs` the same file was 397, 158, 611, 695 and 509 s of work on the
five gates above. Three of the 17 runs have a part of eight past 600 s of work, 757 s at the most.
Nothing refuses such a part (an end-to-end test is not held to the budget) and its `TIMEOUT` is
2,400 s, work plus queue; its waits are what the smaller part shortens.

**Every part has a case in every configuration**, which the gate asks (a doctest run of no case is
an integrity fault but for the three it names, [the gate](gate.md)). The deal puts the eight longest
files first, one to a part, and in `msvc-minimal` those are `live_water_claim`, `live_water_view`,
`mesh_view`, `interactive`, `game_view`, `live_water_meets`, `view` and `walk_view`, each with cases
no capability guards. A long file whose every case is behind a capability, listed in a configuration
without it, would break this: list such a file where its capability is, as
`authored_view_tests.cpp` is.

## The table, written after every green gate

`tools/after-gate.ps1` writes every parted test's rows from the gate's `msvc-debug` logs, the second
looks' logs included, and commits them on main when the configure's refusal passes them; otherwise
it keeps main's table and fails the step ([the gate](gate.md#after-the-gate)). Batch 82's ledger was
the same step by hand, and from the suite's own log alone it lost 29 files: a part that gave up
waiting for the card leaves no case in that log, only in its second look's. Since batch 84 it hands
the writer, beside each kept log, the holds log its run wrote (`-Holds`, next section).

## An end-to-end part's waits, from the holds logs (T273)

Every suite the gate runs writes one JSON line a device hold or give-up to
`<batch>-<preset>-<tag>-holds.jsonl` (`ENGINE_GPU_LOCK_LOG`): the process's exe, the directory it
ran from, `waited_ms`, `held_ms` and the moment it let go. `tools/test-costs.ps1 -Holds` reads them
beside the CTest logs and takes a child's wait off the end-to-end run it belongs to, as a module
test's printed waits are taken off:

- **A child** is a hold from `<build>/bin` (engine-view, engine-host, engine-editor); an end-to-end
  run is a record whose executable is under `<build>/apps/`, and the two must name the same build.
  The test's own process's holds are not children: it prints those itself.
- **Its run** is the one whose window holds the whole wait, from the `start time` minute to the end
  of the `end time` minute, the only resolution CTest writes, read as this machine's local time.
- **Inside two windows** (an `engine_view` part and `engine_cli.gpu` side by side, which happens on
  every gate), the child's name settles it when it is one run's app alone (`apps/engine_view`'s tests
  start `engine-view.exe`), **unless** the waits that gives the run add up to more than the run's own
  seconds, which no run can have: `engine_cli`'s cases start engine-view too, so the name is a
  guess that this check can refute. Then the named waits are left in, with every other wait no
  window or name settles; the summary line counts them.
- **Children wait side by side** (a case starts engine-host and engine-view at once), so a run's
  waits are the union of their spans, never their sum, and each stretch of the union comes off the
  smallest case at least as long, the rule the printed waits follow.

The kept logs' names give the holds log: `<batch>-<preset>-<tag>-LastTest-<time>.log` beside
`<batch>-<preset>-<tag>-holds.jsonl`. `-Whole` takes `-Holds` the same way. A holds line that does
not read (a process killed mid-write leaves one torn) or carries no end or wait is skipped and
counted in the summary: its wait stays in, which errs long, and the refresh after a gate still runs.
Batch 84 wrote the
`engine_view` rows again from gate b83c's two `msvc-debug` logs this way, by the tool and not by
hand (`-CaseFiles` from the sources, since the tree had no build): 410 children's waits off,
3,507 s of union, 56 that nothing settled left in; the rows went from 4,828 s to 1,924 s, which the
table deals as 373 s a part (it was 1,207), and `-Predict -Budget 600` passes. Alone, the part that
gave up took 633 s with 237 s of its own children's waits in it.

What the logs cannot say: a child's wait inside two runs' windows that its name does not settle, or
that the check refutes, stays in a row as work (56 of 466 on b83c), and so a row is an upper bound
on its work. A child that names the test that started it would settle all of them (T290).

## Wave one's line, gates b80 to b82c

Wave one is `msvc-debug`, `msvc-minimal` and `msvc-no-ecs` side by side, each with two GPU chains,
so up to six device tests ask for one card. Seconds a part took (CTest's `Test time`, each part's
own printed waits beside it for the renderer), read from the gates' kept logs, 2026-11-30 to 12-02:

| | b80 | b81 | b82 |
|---|---|---|---|
| `engine_view` 1 to 4, `msvc-debug`, wave one | 1,425 / **1,805** / **1,803** / 1,699 | **1,801** / 812 / 1,674 / 1,622 | 1,215 / **1,805** / **1,801** / 1,593 |
| the same parts' second looks, alone | .2 372, .3 715 | .1 295 | .2 737, .3 772 |
| `engine_view` 1 to 4, `msvc-no-ecs`, wave one | 1,718 / 1,063 / 748 / **1,807** | 1,387 / 705 / 1,180 / 1,554 | **1,806** / 367 / 871 / **1,886** |
| `engine_view` 1 to 4, `msvc-minimal`, wave one | 615 / 252 / 1,472 / 884 | 301 / 218 / 864 / 648 | 425 / 1,123 / 1,134 / 1,334 |
| `engine_view` 1 to 4, `msvc-release`, wave two alone | 323 / 205 / 466 / 622 | 341 / 240 / 463 / 620 | 285 / 376 / 516 / 428 |
| `renderer` 1 to 4, `msvc-debug`, printed waits | 1,698 (timed out) / 700 / 1,426 / 1,011 | 1,484 / 1,252 / 1,367 / 712 | 1,709 / 1,467 / 1,690 / 224 |

Bold: gave up waiting for the card (1,800 s) and ran again alone. Gave-ups a gate: b80 three and a
timeout, b81 two, b82 six; gate b82's six second looks took 3,544 s one after another, an hour of
the gate in which nothing else ran. Two remedies were named then: the off-configurations'
device parts in wave two beside release's, or the parts counts raised by work rows. Both wanted an
end-to-end part's waits read from the holds logs first, which is the section above.

## Where wave one's device seconds went, gates b82 to b83c (T286)

Batch 83's gate ran wave one from 06:56:53 to 09:24:57 (8,884 s), then nine second looks one after
another until 10:47:26 (4,949 s), then release's apps until 11:16: nine parts gave up in one gate.
Each device part of the three suites, as **work + wait** in seconds: the wait is the part's own
printed waits and, for an end-to-end part, its children's by the rules above; work is the rest of
its `Test time`. Bold: it gave up, and its second look took the seconds after it. Read from the kept
logs and holds of gates b82, b82c, b83, b83b and b83c (b82b ran no device part; b82c, b83b and b83c
were follow-ups that ran their reach alone), 2026-12-03:

| part | b82 | b82c | b83 | b83b | b83c |
|---|---|---|---|---|---|
| `engine_view.1` debug | 502 + 713 |  | **320 + 1,481**, alone 702 | 521 + 519 | 365 + 402 |
| `engine_view.2` debug | **953 + 851**, alone 737 |  | **160 + 1,644**, alone 756 |  | **464 + 1,438**, alone 633 |
| `engine_view.3` debug | **199 + 1,602**, alone 772 |  | **372 + 1,429**, alone 491 |  | 366 + 714 |
| `engine_view.4` debug | 407 + 1,186 |  | **521 + 1,280**, alone 510 |  | 563 + 420 |
| `gfx.1` debug | 149 + 0 |  | 145 + 0 |  |  |
| `gfx.2` debug | 137 + 0 |  | 148 + 0 |  |  |
| `renderer.1` debug | **337 + 1,709**, alone 357 |  | **570 + 1,729**, alone 582 |  |  |
| `renderer.2` debug | 736 + 1,467 |  | 695 + 839 |  |  |
| `renderer.3` debug | **646 + 1,690**, alone 782 |  | **126 + 1,718**, alone 521 |  |  |
| `renderer.4` debug | 263 + 224 |  | 598 + 670 |  |  |
| `water.1` debug |  | 519 + 463 | 602 + 253 |  |  |
| `water.2` debug |  | 254 + 178 | 274 + 0 |  |  |
| `water.3` debug |  | 153 + 121 | 140 + 0 |  |  |
| `engine_view.1` no-ecs | **302 + 1,504**, alone 665 |  | **546 + 1,259**, alone 368 | 717 + 246 | **769 + 1,036**, alone 331 |
| `engine_view.2` no-ecs | 196 + 172 |  | 520 + 578 |  | 449 + 283 |
| `engine_view.3` no-ecs | 412 + 458 |  | 293 + 355 |  | 202 + 68 |
| `engine_view.4` no-ecs | **418 + 1,468**, alone 231 |  | **619 + 1,182**, alone 653 |  | 567 + 743 |
| `gfx.1` no-ecs | 46 + 0 |  | 84 + 0 |  |  |
| `gfx.2` no-ecs | 85 + 0 |  | 55 + 0 |  |  |
| `renderer.1` no-ecs | 69 + 0 |  | 48 + 0 |  |  |
| `renderer.2` no-ecs | 218 + 0 |  | 220 + 0 |  |  |
| `renderer.3` no-ecs | 91 + 0 |  | 87 + 0 |  |  |
| `renderer.4` no-ecs | 6 + 0 |  | 64 + 0 |  |  |
| `water.1` no-ecs |  | 576 + 98 | 564 + 82 |  |  |
| `water.2` no-ecs |  | 315 + 567 | 423 + 1,136 |  |  |
| `water.3` no-ecs |  | 154 + 69 | 285 + 721 |  |  |
| `engine_view.1` minimal | 108 + 317 |  | 45 + 0 | 25 + 18 | 10 + 163 |
| `engine_view.2` minimal | 104 + 1,020 |  | 19 + 194 |  | 18 + 122 |
| `engine_view.3` minimal | 109 + 1,025 |  | 181 + 968 |  | 242 + 428 |
| `engine_view.4` minimal | -193 + 1,527 |  | **-195 + 1,995**, alone 258 |  | 172 + 1,124 |
| `gfx.1` minimal | 45 + 0 |  | 89 + 0 |  |  |
| `gfx.2` minimal | 86 + 0 |  | 54 + 0 |  |  |
| `renderer.1` minimal | 58 + 0 |  | 59 + 0 |  |  |
| `renderer.2` minimal | 9 + 0 |  | 11 + 0 |  |  |
| `renderer.3` minimal | 43 + 0 |  | 60 + 0 |  |  |
| `renderer.4` minimal | 4 + 0 |  | 11 + 0 |  |  |

A negative work is the method's error showing: in `msvc-minimal` `engine_view.4`'s own printed waits
and its children's overlap, and the two are added. The rest is plain: **the card was busy most of
wave one** (the gate's own holds covered 6,974 s of b82's 8,645 s and 7,223 s of b83's 8,884, 81%
each, and 3,700 s of b83c's, 72%), **the off-configurations' module parts are cheap** (`renderer`,
`gfx` 4 to 220 s with no wait), and **their device time is in their end-to-end parts and
`water`**: `msvc-no-ecs`'s `engine_view.1` and `.4` gave up on b82 and b83 and its `engine_view.1`
on b83c, and `msvc-minimal`'s `engine_view.4` on b83, each after taking the card from
`msvc-debug`'s parts, which gave up beside them. A part that gave up held a job slot for its 30
minutes and then ran again alone, so the gate paid for it twice.

## The model, and what it reproduces

A scratch model replayed each gate's device tests on one first-come lock: each test's real
sequence of holds (the gaps between them, then their lengths, from the holds logs), each suite's two
chains taking tests in the order the gate started them, `engine_view`'s parts one at a time, a
module test giving up when its time off the card reaches 1,800 s and an end-to-end test when its
wall clock does (its children inherit the deadline of the test main that started them), and a part
that gave up run again alone after its wave. It is checked against b83 first: it gives up 3 of the
nine (`msvc-debug`'s `engine_view.1` and `.2`, `msvc-no-ecs`'s `engine_view.1`, all three among the
real nine) and runs wave one in 8,004 s against the real 8,884, so it reads the line as shorter
than it was, and its second looks (1,590 s against 4,949) much shorter. Its numbers are for
ranking candidates, not for promising a wall clock. Seconds from wave one's start to release's end,
with the tests' gaps as measured and stretched by 1.3 (a slower machine's), and the give-ups it
predicts:

| candidate | b82 | b83 | b83c | give-ups |
|---|---|---|---|---|
| today's line | 9,674 / 10,296 | 11,205 / 11,622 | 4,817 / 5,226 | 2, 3, 0 |
| no deadline at all | 8,800 / 9,229 | 9,902 / 10,334 | 4,817 / 5,226 | none |
| the off-configurations after `msvc-debug` | 9,276 / 9,908 | 10,482 / 11,156 | 5,890 / 6,597 | none |
| **the off-configurations' device tests beside release** | **8,360 / 8,687** | **9,379 / 9,628** | **4,826 / 5,223** | none |
| one queue of two for all three suites, longest first | 10,142 / 10,977 | 10,848 / 11,555 | 6,192 / 6,948 | 1, 3, 0 |

The third row is what the row asked for as "the off-configurations' device parts after
`msvc-debug`'s"; the fourth puts them in wave two, which runs release's apps alone today and leaves
the card mostly idle (release's parts held it 636 s of b83's 1,619). Under it the closest any test
came to its deadline was `msvc-debug`'s `engine_view.1` at 1,597 s. A gate's own deadline sized by
its queue is close to the second row and needs `tests/support/test_main.cpp` and the build to
carry a deadline set at run time; one queue across three build trees would have the suites' CTest
runs write one `LastTest.log` each in a tree another run is writing, and loses on every gate here.

## The line the gate runs

**`tools/gate.ps1 -Line split` runs the fourth row; `-Line whole`, the default, is today's line**,
kept selectable so that a gate the split misjudges can be run again the old way with nothing else
changed. Under `split`, before wave one, each off-configuration's tests under the suite's filter are
listed with its own build tree's ctest: its device half is the tests labelled `gpu` less those
labelled `config_invariant` (which an off-configuration runs with no driver,
`-SkipInvariantGpu`), and its first half is everything else. Wave one is `msvc-debug`'s whole suite
beside the two first halves; wave two is release's apps beside the two device halves. A half is a
filter of names (`^(a|b\.1)$`, every metacharacter escaped), never a label: `dev.ps1 test` takes
one filter, and a name list is what CTest can be held to. The device half completes its suite's
record (one `suites.<preset>`: both halves' filters, logs and second looks; red when either half
is, and red with no verdict when the device half kept no CTest log of its own, since its first
half's records cannot stand for tests that never ran), its logs carry the tag `device`, and a
give-up in it is looked at alone after wave two. **A preset falls back to whole on its own**: its
tests cannot be listed (no ctest, a ctest that fails, a list that counts more tests than it names,
which would leave one in neither half), a half's filter would be past 24,000 characters (a command
line holds 32,767; CTest's regex took 30,001 characters of names), or its filter lists no test there; the console
says why (`LINE <preset> runs whole in wave one: <why>`) and the verdict keeps it (`split`). Every
path is a scenario of `tools.gate_scenarios` over stand-ins (the halves at their barriers beside
release, a give-up in the device half, the merged record, a preset that cannot be listed), and the
split's halves and fall-backs are `tools.gate`'s unit cases.

What a gate under `split` should show, to be read against the table above when it has run
(roadmap T274): no off-configuration part giving up in wave one, `msvc-debug`'s `engine_view` and
`renderer` parts' waits down by what the off-configurations held beside them, and wave two longer
by about what the off-configurations' device parts take with release's beside them.

## No chain without a driver (T394)

A run given no driver (`tools/dev.ps1 test -NoDriver`) opens no device, so
[the two GPU chains](what-to-run.md#two-gpu-chains) have nothing to order in it. It held them all the
same, because a chain was a `RESOURCE_LOCK` property fixed at the configure and the switch is thrown
when the run starts. Read from ten builders' logs of
2026-12-21: twelve tests of 940 s took 782 s at four jobs, and the night's runs, replayed without
the two locks, come to 8,909 s of wall against 11,643 with them. The replay is a
prediction; a run measured is below.

**The locks are given when `ctest` starts.** The configure deals the chains as before and writes
them to `build/<preset>/gpu-chains.cmake` (`engine_write_gpu_chain_script`,
`cmake/EngineTestDeal.cmake`): one `set_tests_properties` a test, inside an `if` that skips them all
in a `-NoDriver` run. CTest includes the script through the directory property
`TEST_INCLUDE_FILES`. Four choices in it:

- **It adds the lock with a driver; it does not take one away without.** A second `RESOURCE_LOCK`
  given to a test joins the first and never replaces it (CMake's own source at 3.28 and 4.3, read
  2026-12-22; its documentation does not say), so a script could not take a chain away. Each line
  names every lock the test holds, the window's `e2e_apps` too, so it would say the same under the
  other rule.
- **It hangs on the tree's last directory**, `cmake/gpu_chains`, which declares nothing else. A
  directory's scripts are read before its own tests, and a property for a test CTest has not met is
  dropped without a word, so on the top directory the script would do nothing.
- **The variable is one of its own**, set with the other four by `tools/lib/NoDriver.psm1` alone.
  The GPU lock's switch at `0` says that nobody asks for the lock, not that no device can open; a
  run that had only that and dropped the chains would open two devices at once.
- **The variable is not believed alone.** The script drops the chains when `ENGINE_TEST_NO_DRIVER` is
  `1` and `VK_DRIVER_FILES` names the form's own missing file, `no-vulkan-driver.json`; the variable
  left in somebody's shell leaves them held. In an elevated Windows process, where the Vulkan loader
  ignores its driver variables and the run could open devices after all, the form sets nothing and
  [the run is refused](what-to-run.md#the-no-driver-form) (T402).

A script CTest stopped reading would cost a run with a driver its chains, silently. `tools.no_driver`
is what makes it loud: it reads the configured tree both ways, and fails unless every `gpu` test holds
one chain with a driver, none does without, and every other lock is the same in both. It starts no
`ctest` in that tree, for [the reason the build checks start none](test-timeouts.md#the-check) (T403):
it reads the files CTest reads, the script included, through the same `cmake/ReadCTestFiles.cmake`,
and a small tree written in the test holds that reader to CTest's own listing with a driver and
without. A bundle (`tools/package-tests.ps1`) reads CTest's listing, so it carries the locks as it did.

**Memory.** At `-Jobs <n>` a no-driver run may now have `n` of the large test processes open at once
where it had two. The renderer's ten parts and water's six, up to 546 and 477 s each by the cost
table (seconds with a driver), are the longest that no other lock orders, so they are what would meet.
Measured for the renderer when it had seven, below: 235 MB of private memory between the four at once, 161 MB in
the largest. Water's have not been measured. The job count is the bound: nothing here raises it, and a
machine short of memory passes a smaller one.

**Measured on `msvc-debug`** (2026-12-22, `tools/dev.ps1 test -NoDriver -Jobs 4 -Filter
'^renderer[.][0-9]$'`, beside other builds, 83 % of the CPU in use at the start, so an upper bound): the
seven parts, 468 s between them, took 259 s from the first start to the last end, four at a time, six of
them of one chain and 12 pairs of that chain overlapping. `renderer.5` alone was 220 s, so more jobs would
not have ended it sooner. The same run with a driver, holding both chains, is owed; its filter is
`'^renderer[.][0-9]+$'`, since the one above misses `renderer.10`.

**The gate's driverless pass keeps both chains.** The off-configurations' first pass under
`-SkipInvariantGpu` hides the driver with the same function and does not set the fifth variable:
`Enter-NoDriver` sets it only for a caller that asks (`-DropChains`), which `dev.ps1` does for
`-NoDriver`, and removes it for every other. Those halves of the gate end long before `msvc-debug`'s
suite does, so more of their tests at once would save the gate no time and cost memory beside two
other suites.

The Linux containers have no GPU and set no variable, so they hold the chains as before.

## A suite starts its chains first (T398)

**What was seen.** In the merge gate of 2026-12-21 wave one was as long as `msvc-debug`'s suite,
7,221 s at three jobs, and the suite as long as its second GPU chain. The first chain's first test
began 871 s in and the second chain's 1,992 s in, behind tests that never use the card
(`tools.gate_scenarios` 672 s, `water_state` 505 s, `flora`'s three parts 1,118 s, `tools.lint`
419 s). The first chain ended at 4,676 s, and the second then ran on one test at a time for the last
2,542 s (the renderer's five parts, `gfx`'s two and `water.1` among them), with nothing left for the
other two job slots. The three whole gates before it
(2026-12-18 to 12-20) met their first card test 1,090, 1,071 and 878 s in.

**Why.** CTest starts the costliest test first and takes a cost from the test's `COST` property; no
test here had one, and for such a test it uses the average of the seconds it has measured in that
build tree (CMake's page of the property, 4.3). An average says how long a test is and nothing of
the chain behind it: a chain's tests run one at a time, so what matters is all of the chain that is
still to run. The averages were also not that day's seconds: `rocks` (339 s) started before
`engine_view.4` (789 s).

**The rule.** The finalize in `cmake/EngineTesting.cmake`, once it has dealt the chains, gives every
test that holds a chain's lock a `COST`: 100,000 and the seconds its chain has still to run when it
starts, its own included (`engine_order_gpu_chain`, `cmake/EngineTestDeal.cmake`). The seconds are
those the chains are dealt by, from `cmake/test-costs.txt`. Within a chain the longest test goes
first, equal ones by name, and one the table does not know goes last and counts one second. A test
outside the chains gets no `COST`, so CTest goes on ordering those by its averages, longest first.
100,000 is above every `TIMEOUT` in the tree, and so above any average. Which lock a test holds, how
the chains are dealt, and every timeout are as they were. Two job slots go to the chains from the
start and the tests outside them fill the others.

**What CTest does with it**, read in its source at 3.28 and 4.3 (`cmCTestMultiProcessHandler.cxx`), since
its page says less. A project's `COST` is never replaced by a saved average, so the rule holds in a tree
that has run before. With jobs, the tests that failed in the tree's last run go ahead of every cost: after
a red suite they start first, and a chain may start behind them. **A run of one test at a time follows
`COST` too**, and uses no averages: an author's `test -Affected` runs its card tests first and then the
others as registered, so the lint and the documentation check now come after the card tests.

**What it should give back**, by a replay of four gates' logs (each test's measured stretches of
work and of card time, the locks, one card served in order; it reads 1 to 5 % under those waves as they
ran, so these are estimates). Wave one, seconds:

| | 2026-12-18 | 2026-12-19 | 2026-12-20 | 2026-12-21 |
|---|---:|---:|---:|---:|
| As it ran, replayed | 6,734 | 6,033 | 8,864 | 6,898 |
| Chains first, three jobs | 5,709 | 5,428 | 7,865 | 5,814 |
| Four jobs alone | 6,317 | 5,692 | 8,482 | 6,575 |
| Chains first, four jobs | 5,220 | 4,896 | 7,865 | 5,453 |

That is 10 to 18 minutes a gate at three jobs and 17 to 25 at four. How many jobs a gate runs is its
own parameter and did not move.

**The check.** `build.chain_order` (`cmake/CheckChainOrder.cmake`) evaluates the `CTestTestfile.cmake`
files the configure wrote, as CTest does, and starts no `ctest`: it runs inside a CTest run of the same
build directory, and a second one there, even one that only lists, opens the run's own `LastTest.log`
again. It fails naming the test when one labelled `gpu`
has no chain or no `COST`, when a test outside the chains has a `COST` or a `TIMEOUT` as high as the
chains' lowest cost, or when a chain's costs do not fall by its tests' seconds, longest first and as
the table's whole-test rows say. A tree with no chain at all passes only in the no-driver run that asks
to do without them (T394), by all three of its marks: `ENGINE_TEST_NO_DRIVER` is 1, `VK_DRIVER_FILES`
names a `no-vulkan-driver.json`, and that file does not exist. A run that only hides the driver, as the
gate's driverless pass does, keeps its chains and fails here without them. `tools.test_costs` holds the
order and each refusal over fixtures.

**When a test fails in the new order and passed in the old one**, or fails in a suite and passes
alone, two tests depend on each other: one leaves something the other reads, or they share a path, a
port or a window. The order of a suite was never promised and moves with every table. It is a fault
of those two tests and is mended there (a scratch directory of its own, a wait for the event, the
resource lock they really share), never by giving a test a `COST` that puts the old order back.
`ctest --schedule-random` is CTest's own way to look for such pairs.

**What stays in a build tree.** CTest keeps its averages in `Testing/Temporary/CTestCostData.txt`, and
from a test's second run in a tree it averages the `COST` in with the seconds. A
test that leaves the chains, or a tree taken back to before this rule, may find an average there
that a chain's cost has raised, and start early until later runs bring it down. Only the order is
touched; removing the file starts the averages again.

**On `msvc-debug`** (2026-12-22) the chains begin with `renderer.7` at 104,607 and `renderer.1` at
104,611, and the highest cost or `TIMEOUT` of the 184 tests outside them is 3,000; with the finalize's
`COST` line taken out the check fails naming every test of both chains.

**Not shown yet**: a suite's log with both chains begun in its first minute, in a tree that already
holds averages and whose last run was green, is what closes T398; the wave's own length is the next
gate's to measure.

## What is owed

- T394's wall clock with a driver: the renderer's parts at four jobs, from their CTest log, beside a
  run without one (259 s when they were seven; they are ten since T476).
- The renderer's rows from one whole gate, with a row for each of the bounce cache's three files (T476).
- A suite's log under T398's order, both chains begun in the first minute.
- One gate flown with `-Line split` and read against the table (T274).
- The eight `engine_view` parts' measured seconds, work and wait, from the first merge gate that runs
  them, beside the four parts' above; the row closes on that gate showing no second look for a
  give-up of one (T399).
- End-to-end parts held to the work budget, once a few gates' `-Holds` rows show they fit (T290),
  and a child that names the test that started it, so that no wait is left unsettled (T290).
- The renderer's parts: their rows are work, and `renderer.1` and `.3` gave up in `msvc-debug` on
  b82 and b83 beside the off-configurations' `engine_view` parts; whether the split is enough for
  them is the first thing T274 reads.
