# One case alone

A CTest test is a whole test executable, or a part of one. This page is about running one doctest case
of it, still through CTest, with nothing registered for it (roadmap T524, 2026-12-28).

## What it is for

- **A case behind a sanitizer's first report.** AddressSanitizer and UndefinedBehaviorSanitizer end the
  process at the first report, so every case after it in the same executable did not run, and the log
  says nothing of them. W453's three cases stood in one executable, each with a use of the stack after
  its owner was gone: seeing the second and the third took two `add_test` lines that were not kept.
- **One mend taken out to see its case fail**, where the executable holds several such cases and the
  first failure is not the one asked about.

It is not how a change is tested before it is handed over: that is `test -Affected`
([what to run](what-to-run.md#the-two-places-a-change-is-tested)). And **the executable is not started
by hand instead**: CTest gives a test its timeout, its environment and its turn at the card, and a mend
taken out can turn a case that skips into one that waits
([every test has a timeout](what-to-run.md#every-test-has-a-timeout)).

## How the pattern reaches a case

A test's command line is written by the configure, so a pattern given to a run cannot be put on it. It
goes by the environment: `ENGINE_TEST_CASE`, which every process CTest starts inherits and the shared
test main (`tests/support/test_main.cpp`) alone reads. No module's CMake knows of it. With it set, the
main

- adds the pattern to doctest's filters as `--test-case` would. doctest matches it against **the whole
  name** of a case, without regard to upper and lower case; `*` is any text and `?` any one character.
  The filters a part's command line already has (`--source-file=`, `--source-file-exclude=`) stay, and
  a case runs when both let it through;
- empties the variable before the first case, so a test executable that a case starts itself runs what
  its own command line says;
- prints `engine-test: case <n> begins: <name>` on standard error as each case begins, before anything
  of the case runs. A process that a sanitizer or a fault ends has still said how many cases it began
  and which was the last;
- prints `engine-test: ENGINE_TEST_CASE '<pattern>': ran <n> case(s)` when it comes to its end, and exits
  as doctest says. A test that holds no such case exits 0: which test of a selection holds it is not
  something one executable can know.

A test whose command line names its cases itself (`--test-case=`) runs none and says so. To doctest two
such filters are an either-or, and the test's own cases would be counted as the one asked for.

A case marked `doctest::skip()` is not run by its name either, as on any run without `--no-skip`.

## What holds it

`core/platform/tests/named_case_tests.cpp` starts its own executable as a child with the variable set:
one case by its name, a name with commas in it, a name no case has, and a command line with a filter of
its own; and the case the first of them runs fails if it finds the variable still set.
