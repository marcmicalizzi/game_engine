# Test timeouts

Every CTest test of a configured tree has a `TIMEOUT` of its own (roadmap T324), and a case whose
cost is the driver compiling pipelines it has not met is sized for a card that has not met them
(T325). [What to run](what-to-run.md#every-test-has-a-timeout) has the short form.

Written on 2026-12-08 and first built and run on 2026-12-09; every figure below is from those runs
or from the logs it names.

## Before

Until T324 only the tests that can open a device had a `TIMEOUT` of their own: work plus queue,
2,400 s (`engine_test_waits_for_gpu`, `cmake/EngineModule.cmake`), with the end-to-end parts at the
work alone, 600 s, `tools.gate_scenarios` at 3,000 s, one test at 1,650 s and one wall-clock test at
30 s. CTest's listing of an `msvc-debug` tree as configured on 2026-12-07, before T324, holds 204
tests: 38 with a `TIMEOUT`, **166 without** (every module's unit test, every bench's smoke run,
every tool's test, the lint and the documentation check).

A test without one ran under the invocation's default. `include(CTest)` (top of
`cmake/EngineTesting.cmake`) writes `TimeOut: 1500` into the build tree's `DartConfiguration.tcl`
from `DART_TESTING_TIMEOUT`, and ctest(1) documents `TimeOut` as the default for a test the
`TIMEOUT` property or `--timeout` does not cover. It documents that file under the dashboard client
and does not say whether a plain `ctest` run reads it; **a plain run does** (the demonstration
below, 2026-12-09). So **those 166 tests were already bounded at 1,500 s** whenever CTest ran them,
by a number nothing here chose and no listing showed. The row was opened after a `water_state` case
under a hand edit ran on for hours (2026-12-07); that run was therefore not a CTest run of a tree
configured with that default, and most likely the test executable started by hand, which no
`TIMEOUT` reaches either (which invocation it was is not recorded).

## The rule

**A test with no `TIMEOUT` of its own gets 1,500 s**, on every preset: one figure, `_engine_test_timeout_s` in `cmake/EngineTesting.cmake`, set there and changed there. It
is set in `_engine_finalize_tests` (`cmake/EngineTesting.cmake`), which already visits every test of
every directory to deal the GPU chains, so a test registered anywhere — a module's, an app's, a
tool's, a bench's smoke run — is held to it without its author asking; a test that sets its own
keeps it, and no device test's bound moves.

So the change makes the bound **explicit and uniform**, and **no longer**:
set on the test, it is in the files CTest reads, where `build.test_timeouts` checks it, and it holds whether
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

`build.test_timeouts` (`cmake/CheckTestTimeouts.cmake`, run as `cmake -P`, label `build`) reads the
`CTestTestfile.cmake` files of the generated tree, the ones CTest reads, and fails naming every test
whose `TIMEOUT` is missing or not above 0;
on a pass it prints the count and the shortest and longest timeouts. The finalize cannot hold
itself: a test registered after it ran (a deferred call of the top directory's, as
`tools.gate_scenarios` is, which sets its own) or a `TIMEOUT 0` set after it would still have none,
and those files, written when the whole configure is done, show it. A failure is a fatal error reading
`build.test_timeouts: <n> of <total> tests in <build> have no TIMEOUT (or 0) in the CTest files:
<names>`. On the `msvc-debug`
tree of 2026-12-09 the configure printed `Test timeouts: 168 tests with none of their own given
1500 s (T324)` and the check passed, printing `206
of 206 tests have a TIMEOUT; the shortest 30.0 s (platform.error_mode), the longest 3000.0 s
(tools.gate_scenarios)`.

**It starts no `ctest`** (T403, 2026-12-22; its first run on `msvc-debug` read 221 of 221 tests, the
number `ctest -N` gives there, in under a second). Until then it read `ctest
--show-only=json-v1`, which took it 1 to 32 s. It runs inside a CTest run of the same build directory,
and CTest opens a log for a listing too: it writes `LastTest.log.tmp`, removing one that is there, and
renames it to `LastTest.log` when it closes. The run around it is still writing a file of that name. No
damaged log was seen on Windows; on Linux a run loses its log to the listing's ([below](#on-linux)).
Now `cmake/ReadCTestFiles.cmake`, which `build.chain_order` and `tools.no_driver` share, evaluates
the files as CTest does: subdirectories, included scripts, a property for every test of its name.
The seconds print as the files hold them, `30 s` and not `30.0 s`.

**It cannot pass by seeing less.** The finalize counts the tests of every directory from CMake's own
list and gives both checks the number (`ENGINE_TEST_REGISTERED`, in their environment). Files that show
fewer fail: `add <n> tests and the configure registered <m>`. More is right, since
`tools.gate_scenarios` is registered after the count. Run by hand, without the variable, a check compares
nothing. `tools.test_costs` holds each refusal over fixtures.

**The demonstration** that settled the default (2026-12-09, a scratch project, never the tree):
`DART_TESTING_TIMEOUT` set to 5 before `include(CTest)`, and three tests, one with `TIMEOUT 5`, one
with none that exits at once, and one with none that sleeps 30 s after starting a detached child of
its own. A plain `ctest -V` printed `Test timeout computed to be: 5` for all three and ended the
sleeper at 5.10 s with `***Timeout`: the file's `TimeOut` reaches a run that names no `--timeout`.
The child the killed test had started was gone when CTest returned, so a timed-out test does not
leave its own children running on Windows.

### On Linux

**`cmake/ReadCTestFiles.cmake` sees every test CTest lists** (T403, 2026-12-23; Ubuntu 24.04, CMake
3.28.3, Ninja 1.11.1, Clang 18.1.3 for the two Clang presets and GCC 13.3.0 for the other; taken
natively on a machine with no driver, not in the project's container). One tree a preset, configured
and with no target built:

| Preset | registered by the configure | read by `build.test_timeouts` | listed by `ctest -N` |
|---|---|---|---|
| `linux-clang-debug` | 220 | 220 | 220 |
| `linux-gcc-release` | 220 | 220 | 220 |
| `linux-clang-asan` | 220 | 220 | 220 |

The names agree too, not only the counts. `build.chain_order` reads the same tests: 38 in the two
chains and 182 outside them. All 220 are registered before the finalize counts, because
`tools.gate_scenarios`, the one a deferred call adds, is `msvc-debug`'s alone. `linux-clang-minimal` and
`linux-clang-no-ecs` register other sets and were not counted.

**Windows has four more.** The merge gate of 2026-12-23 ran the same registrations: on `msvc-debug` the
check read 224 of 224 (the 221 above is the day before's tree), and in the project's container
`linux-clang-debug` and `linux-gcc-release` each ran 220 tests, the same names. The four are
`tools.gate_scenarios`, `platform.error_mode`, `tools.check_no_listeners` and `webview`, each registered
on Windows alone. Both build checks passed in the container, but its log does not hold the number they
read.

The three commands, the last two only while no `ctest` runs in that tree, since each replaces the tree's
log:

```
grep -o 'ENGINE_TEST_REGISTERED=[0-9]*' build/<preset>/CTestTestfile.cmake
ctest --test-dir build/<preset> -R '^build\.(test_timeouts|chain_order)$' -V
ctest --test-dir build/<preset> -N
```

What carries over is that the three numbers agree, not 220: another tree registers another count. The
files are a function of the tree, the preset, the generator, the CMake version and which tools the
configure finds (`pwsh`, `git`, `bash`). The container of `tools/linux-build.ps1` is the same Ubuntu with
the same CMake and has all three, so the agreement should hold there, and the same commands in it
confirm it.

**A run keeps its log, and with a listing inside it would not.** Shown on `linux-clang-debug` the same
day: a whole `ctest -j 2` run, with 176 tests not run and 4 failed for want of the binaries nothing had
built, left a `LastTest.log` of 5,985 lines that names all 220 tests, `build.test_timeouts` with its
count among them. The checks run by hand over the three trees wrote no file in any, nor a `Testing`
directory where they were started. A scratch project of three tests, the middle one `ctest
--show-only=json-v1` over its own build directory, shows what T403 took away: all three passed, and
`LastTest.log` held three lines and none of the tests, the listing's.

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

The reflection shortcut's case in `systems/water/tests/resolve_sweep_water_tests.cpp` is a standing
form the suite runs and a long form behind `ENGINE_WATER_RESOLVE_LONG_CASES=1`. The base's case made
three renderers on each of two grounds, the layered one's three traced resolves among them, and
took 603 s in its author's first device run against the 600 s of work a part has. The standing form
makes two renderers on the plain basin: the full form and the shortcut. It keeps what the base's
case held there: bit 22 reaches the word a renderer is made with exactly where the resolve traces,
and on a ground with no layers and no bounce's cache the shortcut draws the full form's ids and
bytes (0 pixels moved). What only the long form holds is the shader reading the bit: on the layered
ground it moved 487 pixels (worst 19 of 255), every one a pixel whose reflection met something (490
did, 0 moved outside them), and on the plain ground none.

Measured 2026-12-09 on the RTX 5090 in `msvc-debug`, the device as it is and as `titanxp`, the card
otherwise idle of this row. **Cold** means the driver's own shader cache pointed at an empty scratch
directory for the process (`__GL_SHADER_DISK_CACHE_PATH`, as [gfx](../subsystems/gfx.md#the-pipeline-cache)'s
measurement of the engine's cache did; nothing was cleared), with the engine's pipeline cache off as
in every test. A copy of the executable at a new path is **not** cold: copies at a path the driver
had never seen ran the standing form in 1.9 s (device) and 1.8 s (`titanxp`), so the driver's cache
does not key on the executable's path. Seconds of the case's or the part's own run:

| | device as is | `titanxp` |
|---|---|---|
| standing form alone, cold | 198 | 39 |
| standing form alone, warm (its cache directory's second run) | 10 | 2.6 |
| standing form inside `water.2`, cold | 86 | 1.6 |
| the file's three cases inside `water.2`, cold | 238 | 106 |
| `water.2` whole, cold | 477 | 383 |
| `water.2` whole, the machine's own cache | 130 | 112 |
| the file's three cases inside `water.2`, the machine's own cache | 6.7 | 5.5 |
| long form alone, cold | 1,144 | not run |

Alone and cold, the standing form compiles every traced resolve the plain basin draws with; inside
its part the cases before it have compiled those, and what is left is the traced water module for
bit 22, 86 s. On `titanxp` nothing traces, the shortcut's word is the plain one's, and it costs
nothing more. **Cold, `water.2` as then dealt stood under its 600 s on both tiers**; its slowest case cold is
`water dry bank: ground outside an outline is dry ground, whatever its height` (143 s and 156 s),
which this row does not touch. The long form alone and cold is 1,144 s, under the part's `TIMEOUT`
of work plus queue and nearly twice the work a part has, which is why no suite runs it.

**Why the cost table does not hold the cold figure.** `cmake/test-costs.txt` is written from the
gate's console logs, where every card has met the suite's pipelines, so the file's row is its warm
cost, 7 s (6.7 s here, the slowest of the two tiers). A cold card — the GPU server after a driver
change, a weekly runner, a fresh machine — pays the part's cold figure once a build. The figures
above were taken with the file in `water.2`; the row's move from 9 s to 7 s deals it into `water.3`
instead, which cold took 974 s on the RTX 5090 and 685 s as `titanxp` (the file's cases about 236 s
and 90 s of them). **That part is over its 600 s cold with or without this file**: its other cases
alone are about 737 s and 594 s, `water reflect: a far bank of sand under the masks reflects as
sand, not the first layer` 315 s and 299 s of it. A deal made from warm costs cannot see that, and
the merge's gate, which runs warm, does not meet it. A cold card does: the part still ends inside
its `TIMEOUT` of work plus queue, 2,400 s, but not inside the 600 s of work the deal planned for it.

**One more traced water pipeline a cold card compiles** (R329, 2026-12-21).
`systems/water/tests/reflect_ambient_scene_tests.cpp` draws one renderer with
`renderer.water.reflect_lite=ambient`, whose word is bit 22 alone. The standing form above draws bits
22 and 26 together, and the only other maker of bit 22 alone is the long form, which no suite runs; so
the part that holds the new file compiles one traced water module more than before, about the 86 s of
the table's third row by that measure (not yet timed), and its other two renderers' full form with the
bounce on if nothing earlier in the part drew it. Its row in `cmake/test-costs.txt` is an estimate of
its warm cost until a device has run it. A new file also deals the parts again: which part holds
it, and what stands beside it cold, is read from the configure as below.

**The table holds a cold figure after a night that changes the water's shaders** (T386, 2026-12-21):
the merge's gate then meets the pipelines cold itself, and its rows, 324 s for the shortcut's file and
453 s for `reflect_scene_tests.cpp`, are what the suite's four parts are dealt by until a warm gate
writes them again ([the water suite in four parts](parts-and-the-line.md#the-water-suite-in-four-parts-t386)).
The parts named above are the three of 2026-12-09, and the file is the `resolve_class_water_tests.cpp`
of that date, which held seven cases by 2026-12-23 and is three files since
([the water's three long files, split](parts-and-the-line.md#the-waters-three-long-files-split-t454)).

**When the long form runs.** A change to the water reflection's shortcut (`renderer.water.reflect_lite`,
`gfx::k_resolve_diagnose_water_reflect_lite`, `shade_hit`'s `lite` in `domain/gfx/shaders/hit_shade.slang`, which `water_reflect.slang` computes from the word) or to
what the layered ground's reflected hit reads runs it once on a device before it is handed over. So does
a change to the reflection's own pass (R380, `renderer.water.reflect_pass`), whose cases in
`systems/water/tests/water_reflect_pass_tests.cpp` have a long form under the same variable, for the
pipelines no standing case draws; its part is the one whose command names that file:

```powershell
$env:ENGINE_WATER_RESOLVE_LONG_CASES = '1'
pwsh tools/dev.ps1 test -Preset msvc-debug -Filter '^water\.<n>$'
```

Through CTest, so the part's own `TIMEOUT` bounds it, never the executable started bare. `<n>` is the part whose command names `resolve_sweep_water_tests.cpp`: after a configure, `ctest --preset msvc-debug -N -V -R '^water\.'` prints each part's command with its `--source-file=` list, and the deal follows `cmake/test-costs.txt`, so read it each time rather than remembering it.
