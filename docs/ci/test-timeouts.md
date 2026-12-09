# Test timeouts

Every CTest test of a configured tree has a `TIMEOUT`, so that a case that never converges ends
(roadmap T324), and a case whose cost is the driver compiling pipelines it has not met is sized for
a card that has not met them (T325). [What to run](what-to-run.md#every-test-has-a-timeout) has the
short form.

## Before

Until T324 only the tests that can open a device had a `TIMEOUT` of their own: work plus queue,
2,400 s (`engine_test_waits_for_gpu`, `cmake/EngineModule.cmake`), with the end-to-end parts at the
work alone, 600 s, `tools.gate_scenarios` at 3,000 s and one wall-clock test at 30 s. Of the 204
tests of an `msvc-debug` tree configured at `bf577905c`, 38 had one and **166 had none**: every
module's unit test, every bench's smoke run, every tool's test, the lint and the documentation
check. A test with none runs under the invocation's default. CTest's is the `TimeOut` line
`include(CTest)` writes into the build tree's `DartConfiguration.tcl` from `DART_TESTING_TIMEOUT`,
1,500 s, where the invocation reads that file; it is not a number anything here chose or a reader
of the tree sees, and a run that does not read it (a bare executable, a hand-made CTest file) has no
bound at all. On 2026-12-07 a `water_state` case under a hand edit that never converged ran on
for hours, four cores and a build place held beside the forest's flights.

## The rule

**A test with no `TIMEOUT` of its own gets work plus queue**, `ENGINE_TEST_WORK_TIMEOUT_S +
ENGINE_TEST_GPU_LOCK_WAIT_S`: 2,400 s on every preset but the GPU server's, 9,000 s on
`linux-server` and `linux-server-debug` (whose work is 7,200 s). It is set in
`_engine_finalize_tests` (`cmake/EngineTesting.cmake`), which already visits every test of every
directory to deal the GPU chains, so a test registered anywhere — a module's, an app's, a tool's, a
bench's smoke run — is held to it without its author asking; a test that sets its own keeps it.

Why that number and not another:

- **The same number a test that can wait has.** A test that opens no device still queues: at the
  gate three suites run side by side at three jobs each beside the containers, and it waits for
  cores where a device test waits for the card. One number for every test of a tree is one a
  reader holds in mind, and it moves with the preset's work budget where the machine is slower.
- **Not a multiple of the cost table's row.** `cmake/test-costs.txt` holds rows for the parted
  tests' files and for the unparted tests labelled `gpu` (`tools/test-costs.ps1 -Whole`), all of
  which carry a `TIMEOUT` already; it holds no row for a test without one, so a multiple of its row
  would be a multiple of nothing for every test the rule is for.
- **Room for an honest slow run.** A timeout that ends a slow run on a loaded night is a red gate of
  its own. The longest tests without a `TIMEOUT` at the merge gate of 2026-12-08 (every suite beside
  the others and the containers), from the gate's own console logs:

  | Test | `msvc-debug` | `msvc-no-ecs` | `linux-clang-debug` | `linux-gcc-release` |
  |---|---|---|---|---|
  | `flora` | 819 s | 847 s | 509 s | 212 s |
  | `water_state` | 443 s | 503 s | 481 s | 285 s |
  | `tools.lint` | 400 s | 200 s | — | — |
  | `rocks` | 352 s | 355 s | 254 s | 58 s |
  | `bench.physics` | 216 s | 208 s | 120 s | — |

  `flora` at 847 s is the longest, so the rule leaves it 2.8 times its worst, 1,553 s of room; it
  ran 601 s on the GPU server. The sanitizer presets are slower than
  these and were not measured here; they have the same 2,400 s.
- **A hang costs 40 minutes instead of a night.** That is the price of the room, paid only by a
  test that never ends.

## The check

`build.test_timeouts` (`cmake/CheckTestTimeouts.cmake`, run as `cmake -P` with this build's
`ctest`, label `build`) reads CTest's own listing of the generated tree, `ctest --test-dir
<build> --show-only=json-v1`, which is what a run will do, and fails naming every test whose
`TIMEOUT` is missing or 0; on a pass it prints the count and the shortest and longest timeouts. The
finalize cannot hold itself: a test registered after it ran (a deferred call of the top directory's,
as `tools.gate_scenarios` is, which sets its own) or a `TIMEOUT 0` set after it would still have
none, and only the listing shows that. Taking the finalize's setting off one test fails the check
with that test's name (the line and what it printed are below).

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
the file's set that has none. A timeout is a fault of the test or of the change under it, never of the machine:
read what that case was doing before raising anything.
## The shortcut's case, cold (T325)
