# One case alone

A CTest test is a whole test executable, or a part of one. This page is about running one doctest case
of it, still through CTest, with nothing registered for it (roadmap T524, 2026-12-28):

```powershell
tools/dev.ps1 test -Filter '^containers$' -Case 'FlatMap: empty map behaves'
tools/linux-build.ps1 -Preset linux-clang-asan -Test -Filter '^containers$' -Case 'FlatMap: empty map behaves'
```

`-Filter` is the regex on CTest tests it always was, and `-Case` is the doctest case in them. Without
`-Filter`, or with `-Affected`, every test executable selected is started to look for the case, which is
right only when nobody knows which one holds it.

## What it is for

- **A case behind a sanitizer's first report.** AddressSanitizer and UndefinedBehaviorSanitizer end the
  process at the first report, so every case after it in the same executable did not run, and the log
  says nothing of them. On 2026-12-28 three cases of one executable each used the stack after its owner
  was gone: seeing the second and the third took two `add_test` lines that were not kept.
- **One mend taken out to see its case fail**, where the executable holds several such cases and the
  first failure is not the one asked about.

It is not how a change is tested before it is handed over: that is `test -Affected`
([what to run](what-to-run.md#the-two-places-a-change-is-tested)). And **the executable is not started
by hand instead**: CTest gives a test its timeout, its environment and its turn at the card, and a mend
taken out can turn a case that skips into one that waits
([every test has a timeout](what-to-run.md#every-test-has-a-timeout)).

## What is handed on

The name as it stands in the source, quoted for the shell; a `\"` in the source is a plain `"` here. One
change is made to it, so that doctest reads one pattern and not two or none (`ConvertTo-TestCasePattern`,
`tools/lib/TestCase.psm1`):

| In the name | Handed on | Why |
|---|---|---|
| a comma | `?` | doctest splits a filter at commas, and about a third of the tree's case names hold one |
| a backslash | `?` | doctest's own escape before a comma |
| a run of characters outside ASCII | `*` | a name is UTF-8 in the executable, several bytes a character, and a Windows process hands its environment over in the machine's code page |

What the pattern matched besides, if anything, is in the names printed: each test's first eight, with how
many more there were, and all of them in CTest's log. An empty or blank `-Case` is refused before
anything is built, as is one that holds a control character.

## A pattern that matches nothing is a failure

doctest exits 0 when no case matches, and CTest passes the test: a mistyped name would read green. So the
run reads CTest's log when it ends and prints what each test ran, here over three tests:

```
test-case: containers ran 1: FlatMap: empty map behaves
test-case: ran none: base, memory
test-case: 'FlatMap: empty map behaves' ran 1 case(s) in 1 of 3 test(s) started
```

**It fails when no case ran in any of the tests selected**, and when no test that runs cases was
selected at all. Where `-Filter` selects several tests, or the parts of one module, the case lives in
one of them: the others are named as having run none, and that is not a failure. The count is for whoever
has a number to hold it to, such as the three cases a pattern with `*` was meant for: the run does not
know the number and does not guess it.

A failed test is a failure as before, and the lines are printed before it is told. What is counted is
the cases that **began**. A case that begins and returns at once because the machine has no device, or
that a sanitizer ends, has run in this sense, and the test's own output says which it was.

## What it does not start

With `-Case`, only the CTest tests labelled `unit` are started: those that run the shared test main over
an executable's cases, the modules' and the applications' end-to-end ones alike. The benches' smoke
runs, the lint, the documentation and structure checks and the tools' own tests are left out whatever
`-Filter` says, since each would pass without having looked for the case.

Left out as well are the few `unit` tests that name their cases on their own command line, by their
labels `frame_loop` and `generators`. The first are engine-view's frame loop tests, whose cases are
marked `doctest::skip()` and run nowhere else: they are run by the test's name, with `-Filter` alone. The
second are each host's `<host>.generators`, whose cases are in the host's own test as well, where `-Case`
finds them.

`-Case` is refused with `-SkipInvariantGpu`, which is the merge gate's pair of passes over a whole suite.

## How the pattern reaches a case

A test's command line is written by the configure, so a pattern given to a run cannot be put on it. It
goes by the environment: `ENGINE_TEST_CASE`, which every process CTest starts inherits and the shared
test main (`tests/support/test_main.cpp`) alone reads. No module's CMake knows of it. The tool sets it
for its own run and puts back what was there; a run with no `-Case` clears it, so a pattern left in a
shell never turns a suite into a run of one case. With it set, the main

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

## In a Linux container

The pattern crosses into the container as `tools/linux-build.ps1` sets everything else there: `-e` and
`ENGINE_TEST_CASE=<pattern>` are two elements of the argument list docker is started with, so no shell
reads the name and the container's script holds none of it, as with
[the filter](local-linux.md#how-the-filter-reaches-ctest). The caller's own `ENGINE_TEST_CASE` is not
handed in.

The log is in a volume the host does not read, so it is read in there: after `ctest`, the script runs
`tools/ci/test-case-verdict.ps1` over it, by the same rule and in the same words as `tools/dev.ps1`. The
container's status is CTest's own where CTest failed, and otherwise the verdict's. It is given back by an
`exec` too and never by `exit`: the container's bash is a login shell, which on `exit` runs its user's
`~/.bash_logout`; Ubuntu's clears a console that is not there, fails, and under `set -e` made a case that
had run and passed end with status 1 (found by the first such run, 2026-12-31). Without `-Case` the
script is what it was, its last line an `exec` of `ctest`. The old log is removed before `ctest` starts,
so that a run which wrote none is never judged by the one before it.

`-Repeat` goes with `-Case`: the case is run up to that many times and still counts once. Each preset is
judged for itself, so `-Preset all` fails at one whose build does not hold the case, as the minimal build
holds none of a capability's: name the preset.

## What holds it

`core/platform/tests/named_case_tests.cpp` starts its own executable as a child with the variable set:
one case by its name, a name with commas in it, a name no case has, and a command line with a filter of
its own; and the case the first of them runs fails if it finds the variable still set.
`tools.build_tree` holds the reading of the log over logs written in the test, and `tools/dev.ps1 test
-Case` against a stand-in `ctest`: what it is asked, the count, a run in which no case ran, one that
failed, a pattern left in the caller's session, and the refusals. `tools.linux_build` holds the list
docker is handed and the script's test step as text, the step's statuses by running it in bash over
stand-ins for its programs, the verdict's three exits, and the refusals. It starts no container.
