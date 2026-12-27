# ADR-0093: A test that has failed never ends as a skip, and a process that gives up leaves word first

- **Status:** Proposed
- **Date:** 2026-12-23
- **Plan references:** docs/plan/09-testing-profiling.md §9.1; supersedes in part decision 5 of [ADR-0049](0049-tests-take-the-gpu-lock-per-device.md); roadmap T423
- **Docs touched:** `docs/subsystems/gpu_lock.md` ("Failed beats skipped"), `docs/subsystems/platform.md` (`core/platform/process.h`), `docs/roadmap.md` (T423, T443, T444)

## Context

ADR-0049's decision 5 makes giving up on the GPU lock an outcome of its own: the process whose wait runs out exits with 75, a parent that takes part in the lock ends with 75 when a child does, and CTest reports 75 as a skip. It says so of every process, whatever that process had done before. A test executable runs dozens of cases, so one whose third case had failed and whose thirtieth ran out of queue was reported as skipped, and the failure stood in its output alone.

Two errors have to be kept apart. A failure must never read as a skip: a skip is run again or passed over, and a failure is not. A skip must never read as a failure: on a busy card a suite would turn red for nothing. They meet where a child gives up. A case that speaks to an `engine-host` over a socket sees the give-up as a dropped connection, and its own assert fails; that failure is the give-up's effect. The same assert failing beside a child that is well is a failure. So at a run's first failure the question is which came first, and the alternatives were:

- **Count every failure.** The first error is gone and the second is made: a busy card turns the socket suites red.
- **Wait a while for a child's exit code before the failure counts.** Written first, with a bound of five seconds. Any child whose wait ran out inside the bound hid a failure that had come before it, related or not, and every ordinary failure beside a live child cost the bound.
- **Have the process that gives up say so before it ends**, where its parent can look without waiting. No bound and no exit code are needed, if the word is there before the connection drops.

## Decision

1. **A test executable in which something has failed ends with 1, whatever wait runs out after that**, its own or a child's. One in which nothing has failed ends with 75, as decision 5 of ADR-0049 has it. This supersedes that decision where it gives 75 to every process whose wait, or whose child's, runs out; the deadline, the skip code, the timeouts and the end of a parent for a child's 75 stand. Whoever ends a process for a wait asks `platform::gave_up_exit_code()` for the code, and the shared test main is the one that answers other than 75.
2. **A process that is about to end with 75 leaves word first**: an empty file named by its pid, `gave-up-<pid>`, in the scratch directory of the test run it belongs to (`ENGINE_TEST_RUN`), before anything it has open closes. A process that ends with 75 for a child's leaves its own. One that ends with another code leaves none, and outside a run nothing is written.
3. **The first failure of a run is judged at once, by that word and by nothing else.** An uncollected child's word is there: the give-up came first and the run ends as a skip, with the failure on a line of its own. It is not there: the failure counts. No exit code is asked and nothing is waited for.
4. **An exception is judged at the first wait on a child inside its unwinding**, since a destructor may wait for a queued child before the test framework hears of the exception.
5. **Where no word can be left, the failure counts.**
6. **A crash of the test counts whatever a child said.** No child's give-up makes its parent crash.

The orderings this gives, in a run in which nothing had failed before. "Word" is an uncollected child's, at the moment the failure is looked at.

| What comes first | What comes after | Exit | On stderr |
|---|---|---|---|
| A give-up, this process's or a child's 75 | — | 75 | `engine-test: ... this test ends here with exit 75 (not run to its end: a skip)` |
| A failed assert, no word | a give-up, this process's or a child's | 1 | `engine-test: ... which had failed already, and this test ends here with exit 1 (failed)`; for a child's also `gpu-lock: ... something had failed in this one before that` |
| A word | a failed assert, the give-up's effect or not | 75 | `engine-test: what failed at <file>:<line> is not counted ...`, then the first row's line |
| An exception, no word at the first wait of its unwinding | a child gives up in that wait | 1 | the second row's lines, and `engine-test: what failed in that case is an exception on its way out of it ...` |
| A word | an exception | 75 | the first row's line; also `engine-test: an exception is not counted ...` where its unwinding waited for no child |
| A give-up that could leave no word | a failed assert or an exception, then a give-up that ends the run | 1 | the second row's lines |
| A word, or none | a crash of the test | 1 on Windows, the signal elsewhere | doctest's report of the crash |
| A failed assert or an exception, no word | no give-up ends the run | 1 | doctest's summary |

The subsystem page has the same table with what remains on each side of it: [gpu_lock, "How a hold works"](../subsystems/gpu_lock.md#how-a-hold-works), at "Failed beats skipped".

A piece of code complies when it ends a process for the GPU lock only through `platform::gave_up_exit_code()` and calls `platform::say_it_gave_up()` before it does so with 75, and when nothing between a failure and its count waits for another process.

## Consequences

- A failed case is red however the run ended, and is not run again for the lock's sake. Whoever reads results needs no new rule: 1 is a failure and 75 a skip, as before.
- A give-up that came first and an unrelated failure after it still read as a skip. The failure is on its line, and the run again shows it.
- A process in a test's tree that ends with 75 by some other road than these two leaves no word, and a socket's failed assert beside it reads as a failure.
- The run's scratch directory has a second reader, beside the proof that a process runs under a test's main.
- A script that starts engine processes and judges them itself is not covered; the MCP check is roadmap T443.

## Revisit when

- A test's processes no longer share a file system with it.
- A process of a test's tree has to give up on the lock and go on.
- The test framework can report an exception before the stack unwinds.
