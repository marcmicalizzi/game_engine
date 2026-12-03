# A part's work budget, and wave one's line at the card

What a parted test's part may cost by the cost table, how the table is kept from going stale, and
what gates b80 to b82c say about the line at the card in the gate's first wave (roadmap T250). How
the parts are dealt is [what to run](what-to-run.md#parts-dealt-by-cost); the gate is
[the gate script](gate.md).

## The work budget, refused at the configure

A test that can wait for the GPU lock has `ENGINE_TEST_WORK_TIMEOUT_S` of work (600 s on every
preset but the GPU server's) on top of `ENGINE_TEST_GPU_LOCK_WAIT_S` of queue
(`cmake/EngineTesting.cmake`). **A part the table says is past its work is refused by the configure**
(`engine_check_part_budget`, `cmake/EngineTestDeal.cmake`, called by `_engine_test_parts`): the
message names the part, its seconds by the table, and the smallest count of parts whose deal fits,
found by dealing again one part more at a time, or says that no count fits because one file alone
is past it. Gate b80's first red was this, found late: `renderer.1` held the card 610 s by a table
34 files short (T249) and timed out behind the line for it.

**An end-to-end test's parts are not held to it.** Its children (engine-view, engine-host) take the
GPU lock in processes of their own and print their waits there, out of the test's log, so
`tools/test-costs.ps1` cannot take them off and an end-to-end row is work and line together. Gate
b82's `msvc-debug` rows give `engine_view` 6,815 s over four parts, 1,092 s of it one file
(`live_water_claim_tests.cpp`), where the same parts took 285 to 516 s each alone in
`msvc-release`'s wave: held to 600 s, no count of parts would fit and every configure would stop.
A module test's own process prints its waits (`gpu-lock: taken after N s`) and the tool takes them
off, so its rows are work. The same refusal runs in `tools/test-costs.ps1 -Predict -Budget <s>`
(exit 3 and an `OVER` line), which is how a new table is checked before it is committed.

At the base of batch 83 the table deals `renderer` 599, 599, 599 and 598 s (one second inside),
`water` 407, 249 and 249, `gfx` 145 and 145.

## The table, written after every green gate

`tools/after-gate.ps1` writes every parted test's rows from the gate's `msvc-debug` logs, the second
looks' logs included, and commits them on main when the configure's refusal passes them; otherwise
it keeps main's table and fails the step ([the gate](gate.md#after-the-gate)). Batch 82's ledger was
the same step by hand, and from the suite's own log alone it lost 29 files: a part that gave up
waiting for the card leaves no case in that log, only in its second look's.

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
the gate in which nothing else ran.

**What the logs settle.** `engine_view.3` in `msvc-debug` is past the 600 s of work a part has even
alone (715 and 772 s, its second looks on b80 and b82), so its files need another part whatever the
line does; and an `engine_view` part in wave one spends most of its time in the line (1,215 to
1,805 s in `msvc-debug` against 295 to 772 s alone). **What they do not settle** is which remedy
shortens the line: neither has run, and an end-to-end part's wait is not in its log, so the table
cannot say how much of a part is work.

**The two remedies, as the row names them**, each to be measured over one gate against these:

1. **The off-configurations' end-to-end parts in wave two, beside release's.** Wave one then asks
   the card for `msvc-debug`'s whole suite and the off-configurations' module tests. `msvc-no-ecs`'s
   `engine_view` parts gave up three times in three gates there; in wave two they would share the
   card with release's four parts (285 to 622 s each, nothing else beside them today), and wave
   two's wall clock grows by about what the two off-configurations' parts take alone, which is not
   measured (their second looks: 231 to 694 s).
2. **The parts counts raised by their holds**: `engine_view` to five or six, by a table whose
   end-to-end rows are work. Raised by today's rows it would re-deal by the line, not by the work.

Both want the same measurement first: **an end-to-end part's children's waits read from the
gate's holds logs** (`<batch>-<preset>-<tag>-holds.jsonl`, one line a device hold with the exe, its
start and `waited_ms`), attributed to the part whose window they fall in, so that its rows are work
as a module test's are and the refusal can hold it too. Within one suite the `desktop` lock runs
`engine_view`'s parts one at a time, but `engine_cli`'s cases start `engine-view` beside them, so a
hold is the part's only when its path and window say so. That is the next row of the line's half,
and nothing of the line is built until it has run (batch 83, T250: the table's half built; the
line's half this design).
