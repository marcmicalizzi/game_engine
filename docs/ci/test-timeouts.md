# Test timeouts

Every CTest test of a configured tree has a `TIMEOUT` of its own (roadmap T324), and a case whose
cost is the driver compiling pipelines it has not met is sized for a card that has not met them
(T325). [What to run](what-to-run.md#every-test-has-a-timeout) has the short form.

**Not yet run (2026-12-08).** The change was written on a night when nothing could be built: the
configure's line, the check and the demonstration below are described from their scripts and from
CTest's documentation, and every statement marked *unverified* waits on them.

## Before

Until T324 only the tests that can open a device had a `TIMEOUT` of their own: work plus queue,
2,400 s (`engine_test_waits_for_gpu`, `cmake/EngineModule.cmake`), with the end-to-end parts at the
work alone, 600 s, `tools.gate_scenarios` at 3,000 s, one test at 1,650 s and one wall-clock test at
30 s. CTest's listing of an `msvc-debug` tree as configured on 2026-12-07, before T324, holds 204
tests: 38 with a `TIMEOUT`, **166 without** (every module's unit test, every bench's smoke run,
every tool's test, the lint and the documentation check).

A test without one runs under the invocation's default. `include(CTest)` (top of
`cmake/EngineTesting.cmake`) writes `TimeOut: 1500` into the build tree's `DartConfiguration.tcl`
from `DART_TESTING_TIMEOUT`, and ctest(1) documents `TimeOut` as the default for a test the
`TIMEOUT` property or `--timeout` does not cover. It documents that file under the dashboard client,
and does not say whether a plain `ctest` or `ctest --preset` run reads it. *Unverified* on this
tree: **most likely those 166 tests were already bounded at 1,500 s**, by a number nothing here
chose and no listing shows. The row was opened after a `water_state` case under a hand edit ran on
for hours (2026-12-07); if the default reaches a plain run, that was the test executable started by
hand, which no `TIMEOUT` reaches either.

## The rule

**A test with no `TIMEOUT` of its own gets 1,500 s**, on every preset: one figure, `_engine_test_timeout_s` in `cmake/EngineTesting.cmake`, set there and changed there. It
is set in `_engine_finalize_tests` (`cmake/EngineTesting.cmake`), which already visits every test of
every directory to deal the GPU chains, so a test registered anywhere — a module's, an app's, a
tool's, a bench's smoke run — is held to it without its author asking; a test that sets its own
keeps it, and no device test's bound moves.

So the change makes the bound **explicit and uniform**, and (if the default applied) **no longer**:
set on the test, it is in CTest's listing, which `build.test_timeouts` reads, and it holds whether
or not an invocation reads `DartConfiguration.tcl`. Why 1,500 s:

- **Room for an honest slow run.** A timeout that ends a slow run on a loaded night is a red gate of
  its own. The longest tests without a `TIMEOUT`, from the suites' console logs of the merge gate of
  2026-12-08 (every suite beside the others and the containers):

  | Test | `msvc-debug` | `msvc-no-ecs` | `linux-clang-debug` | `linux-gcc-release` |
  |---|---|---|---|---|
  | `flora` | 819 s | 847 s | 509 s | 212 s |
  | `water_state` | 443 s | 503 s | 481 s | 285 s |
  | `tools.lint` | 400 s | 200 s | 42 s | 41 s |
  | `rocks` | 352 s | 355 s | 254 s | 58 s |
  | `bench.physics` | 216 s | 208 s | 120 s | 28 s |

  `flora` at 847 s is the longest, 1.8 times under the bound, with 653 s of room. The sanitizer
  presets and the GPU server are slower and were not read here.
- **Not longer than the default.** A first draft gave these tests work plus queue, 2,400 s (9,000 s
  on the server's presets), the number a device test has. Nothing measured needs it, a CPU test does
  not wait for the card, and every hang would have cost the difference.
- **Not a multiple of the cost table's row.** `cmake/test-costs.txt` holds rows for the parted tests'
  files and for the unparted tests labelled `gpu`, all of which carry a `TIMEOUT` already; it holds
  none for a test the rule is for.

## The check

`build.test_timeouts` (`cmake/CheckTestTimeouts.cmake`, run as `cmake -P` with this build's
`ctest`, label `build`) reads CTest's own listing of the generated tree, `ctest --test-dir
<build> --show-only=json-v1`, and fails naming every test whose `TIMEOUT` is missing or not above 0;
on a pass it prints the count and the shortest and longest timeouts. The finalize cannot hold
itself: a test registered after it ran (a deferred call of the top directory's, as
`tools.gate_scenarios` is, which sets its own) or a `TIMEOUT 0` set after it would still have none,
and only the listing shows that. *Not yet run*: by the script's own text a failure is a fatal error
reading `build.test_timeouts: <n> of <total> tests in <build> have no TIMEOUT (or 0) in CTest's listing: <names>`, and the configure prints
`Test timeouts: <n> tests with none of their own given 1500 s` (166 expected on `msvc-debug`, plus
the check itself).

**The demonstration** that settles the default (a scratch project, never the tree): one test with
no `TIMEOUT` that sleeps past a `TimeOut` of a few seconds written into its `DartConfiguration.tcl`,
run by a plain `ctest -V`, whose `Test timeout computed to be:` line names the number it ran under.
If it is the file's, the page keeps "explicit and uniform, no longer"; if it is CTest's
no-default of about ten million seconds, the 166 tests had **no bound at all** before T324 and the
change is what gave them one.

## How a timed-out test reads

CTest ends the test's process when its `TIMEOUT` runs out and counts it failed, not skipped. Its
progress line ends `***Timeout` and the seconds it ran instead of `Passed`, and the summary lists
it among the failures with `(Timeout)` after its name; from the suite of 2026-12-02 (`msvc-no-ecs`),
where `water` ran out its 2,400 s:

```
 32/182 Test #165: water ............................***Timeout 2400.07 sec
The following tests FAILED:
	165 - water (Timeout)                                   gpu unit water
```

CTest's exit code is 8, as for any failure, and `tools/dev.ps1 test` stops with `tests failed (8)`;
it is never the 75 of a test whose wait for the card ran out, which a reader re-runs later. The
test's output up to the end is in `Testing/Temporary/LastTest*.log`, with no doctest summary after
it: the cases that ended have their `--duration` lines there, and the one that ran out is the case of
the file's set that has none. A timeout is a fault of the test or of the change under it, never of
the machine: read what that case was doing before raising anything.

## The shortcut's case, cold (T325)

The reflection shortcut's case in `systems/water/tests/resolve_class_water_tests.cpp` is a standing
form the suite runs and a long form behind `ENGINE_WATER_RESOLVE_LONG_CASES=1`; their costs, cold
(the test executable copied to a path no driver cache has met, never a cleared cache) and warm, on
the device as it is and as `titanxp`, are owed and fill this section once measured, with the water
part that holds the file on both tiers and that file's row in `cmake/test-costs.txt`.

**When the long form runs.** A change to the water reflection's shortcut (`renderer.water.reflect_lite`,
`gfx::k_resolve_diagnose_water_reflect_lite`, `shade_hit`'s `lite` in `domain/gfx/shaders/hit_shade.slang`, which `water_reflect.slang` computes from the word) or to
what the layered ground's reflected hit reads runs it once on a device before it is handed over:

```powershell
$env:ENGINE_WATER_RESOLVE_LONG_CASES = '1'
pwsh tools/dev.ps1 test -Preset msvc-debug -Filter '^water\.<n>$'
```

Through CTest, so the part's own `TIMEOUT` bounds it, never the executable started bare. `<n>` is the part whose command names `resolve_class_water_tests.cpp`: after a configure, `ctest --preset msvc-debug -N -V -R '^water\.'` prints each part's command with its `--source-file=` list, and the deal follows `cmake/test-costs.txt`, so read it each time rather than remembering it.
