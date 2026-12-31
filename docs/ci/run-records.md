# What a build and a test run write down

`tools/dev.ps1 build` and `test` leave three records (roadmap T401): time-stamped **edge lines**, one
line of what the **compiler cache** answered, and one line a test run in a **ledger**. They are for a
reader. Nothing in the tree reads one to decide anything, and none of them changes what is built or
which tests run.

## Why

On 2026-12-22 two readings of the kept logs, one of a night's builders and one of the merge gates,
stopped at the same three questions: what the Windows compiler cache had answered in any build (no
log held a line, where every container's log does); how much of a builder's night was configuring,
compiling, repairing a link or testing; and which of a gate's tests a builder had already run on the
same tree, since nothing tied a run to a commit. Each is cheap to write at the moment it is known and
cannot be worked out afterwards.

## The edge lines

Each is one line that starts with `edge: `, with the local time, the preset, what happened, and the
seconds since it began (the numbers on this page show the form and are not measurements):

```text
edge: 2026-12-22 21:04:11 msvc-debug configure done (38.2 s)
edge: 2026-12-22 21:09:50 msvc-debug link repair begun
edge: 2026-12-22 21:10:31 msvc-debug link repair done (41.0 s)
edge: 2026-12-22 21:12:02 msvc-debug build done (470.6 s)
edge: 2026-12-22 21:12:04 msvc-debug tests begun (affected)
edge: 2026-12-22 21:31:40 msvc-debug tests done (1176.3 s, affected: 41 passed, 1 failed, 0 skipped)
```

- `configure`, `build` and `link repair` end in `done` or `failed`; the script's exit code is what it
  always was. `tests done` is printed whatever the tests said, with the counts; where CTest printed no
  summary it says `no summary, ctest exited <n>`.
- **The seconds do not overlap but in one place**: the build's begin after the configure, and the link
  repair's lie inside the build's. A configure Ninja starts by itself (a changed `CMakeLists.txt`) has
  no edge of its own and is in the build's seconds.
- `-SkipInvariantGpu` runs CTest twice and prints a pair for each, named as the kept logs are
  (`all-invariant-no-driver`, `all-rest`).
- A `build -Affected` with nothing to build prints its old line, `build: nothing; ...`, and no edge.

## The compiler cache's line

After a build, failed or not, one line that starts with `ccache: `:

```text
ccache: 1584 of 1585 compiles from the cache (99.9%: 1584 direct, 0 preprocessed), 1 compiled, 0 not cacheable; the machine's counters 120034 hits, 5021 misses before and 124210, 5340 after
```

or, where the checkout does not use the cache, `ccache: off for this build (<why>)`
([where it is on](local-linux.md#the-windows-half)).

**The first half is this build's own, and it is not the difference of the second.** The containers
print the difference of ccache's counters across their build, which is right there because one
container builds at a time. On Windows several checkouts compile at once into one cache, so that
difference holds everybody's compiles (in the example 4,176 hits and 319 misses, against this
build's 1,584 and 1). So for the length of the build `dev.ps1` sets `CCACHE_STATSLOG` to
`build/<preset>/ccache-stats.log`, begun empty each time, to which every ccache of the build adds
what it answered, and `ccache --print-log-stats` adds that up. The setting names a file to write to:
it changes neither a compile nor a cache key, and a value the caller had is put back. The machine's
counters stand behind it as the check: with no other build running, the two agree.

**The build's own counts are exact from ccache 4.13.5**, the first release that synchronizes the
writes of one build's many compiles to that file
([its release notes](https://ccache.dev/releasenotes.html)). An older 4.13 can lose a few, so its own
half may read a little low. Two builds at once in one build directory share the file, and their counts
are then mixed; where the second cannot begin the file anew, it prints a `record: ` line and no
`ccache: ` line. `--print-log-stats` also prints the cache's size and file limits, which are settings
and not compiles; the line leaves them out.

If ccache gives no answer for the build's own file, the line says `this build's own counts were not
read` and gives the machine's difference by that name, never a zero.

The shader cache keeps no counters to print. Its answers are in the build tree's cost files, one a
shader ([what a build sees](what-to-run.md#the-shader-cache)).

## The test ledger

When `tools/dev.ps1 test` ends, it adds one line of JSON to `build/<preset>/test-ledger.jsonl`:

| Field | What |
|---|---|
| `began`, `ended` | local time with its offset; the build is between them, the tests' own time is `seconds` |
| `commit`, `tree` | `HEAD`'s commit and its tree's hash when the run began. A branch rebased or picked elsewhere has new commits; where `dirty` is false, the same `tree` is the same files |
| `dirty` | whether anything differed from that commit, untracked files included, as `-Affected` counts them |
| `preset` | |
| `select`, `filter`, `base`, `base_commit` | `all`, `affected` or `filter`; the `-Filter`; the `-Base` as given and what it was then |
| `jobs` | `-Jobs`; 0 is the preset's own |
| `no_driver`, `skip_invariant_gpu` | the two switches: with `no_driver` every GPU case skipped inside a test that passed |
| `case`, `cases` | the pattern of [`-Case`](one-case.md) and how many cases it ran: such a run says nothing of the tests' other cases. `null` with no `-Case`; `cases` also where the run ended before they were counted |
| `result` | below |
| `passed`, `failed`, `skipped` | tests, over both passes where there are two. CTest counts a skipped test among the passed; here it is only in `skipped`. `null` is not known |
| `seconds` | CTest's, by the clock |
| `failed_tests` | their names |
| `logs` | the names of the kept CTest logs, in the same tree under `Testing/Temporary/`, which list every test that ran (the newest sixteen are kept) |

| `result` | |
|---|---|
| `passed` | every test selected ran and passed |
| `failed` | a test failed, or CTest did |
| `skipped` | nothing failed, and a test gave up waiting for the GPU lock (exit 75) |
| `empty` | CTest ended well and the selection held no test, or with `-Case` no case ran: not a pass |
| `interrupted` | CTest was begun and did not end (Ctrl+C) |
| `not-run` | the configure or the build failed, or the run was refused, before a test |

A run whose process is killed from outside leaves no line. **Nor does a run that is not `dev.ps1`'s**:
the Linux containers (`tools/linux-build.ps1`), the GPU server (`tools/remote-build.ps1`) and a
packaged bundle start `cmake` and `ctest` themselves, and leave no edge line either.

**Where it lives, and why.** In the preset's build tree. Git ignores it there; it stands beside the
logs it names; it goes when a worktree is removed or `dev.ps1 clean` runs, as those logs do, and stays
through a `-Fresh` configure, which removes only CMake's cache and its `CMakeFiles/`; and a
slot's outlives the rows that use the slot, which is why each line names its commit. One file a
preset also means that a gate's suites, which run side by side, never write to one file.

**Two runs at once do not tear a line.** The file is opened for one process alone and the line is
written by one call; a run that finds it held tries again for up to five seconds. Opening it to
append would not do: .NET writes at the end it found when it opened, so two runs could write over
each other.

**A record never fails a run.** If git, ccache or the ledger's file does not do what is asked, the
script prints one line, `record: <what> failed, and the run goes on: <why>`, and ends as it would
have.

## Reading them

A night from a builder's log, and the ledgers of a checkout in order:

```powershell
Select-String '^(edge|ccache|ledger|record): ' <log> | ForEach-Object Line
Get-Content build/*/test-ledger.jsonl | ForEach-Object { $_ | ConvertFrom-Json } | Sort-Object began |
  Format-Table began, preset, select, result, passed, failed, skipped, seconds, commit
```

Whether a gate's suite repeats a builder's run: the same `tree`, `dirty` false in both, the same
preset, `no_driver` the same, `case` null in both, and the test among those the run's logs list.

**What holds it.** `tools.build_tree` runs `dev.ps1` against stand-ins for `cmake`, `ctest` and
`ccache`: the edges in order, a failed build's and a failed run's, the ledger's line for each, a run
that exits 75, a ledger that cannot be written, and the cache on (Windows only) and off; and three
processes adding to one ledger at once. `tools.linux_build` holds the cache line's arithmetic on
canned counters. The pure parts are `tools/lib/RunRecord.psm1` and
[`tools/lib/CompilerCache.psm1`](../../tools/lib/CompilerCache.psm1).
