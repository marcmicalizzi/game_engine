# The gate script

The merge gate as a script of the tree (roadmap T217): what it runs, in what order, how it reads a verdict, and the step after it. When to run what, and why the gate is shaped round the GPU lock, is [what to run, and when](what-to-run.md); this page is the script.


Until batch 73 the coordinator gated every batch with scripts written again each time in a scratch
folder — a gate, a re-gate, a tail, a Linux leg, a server leg, a suite runner, an after-step — and
each batch's copy carried the lessons of the one before as comments. T217 made them one script of the
tree, so a lesson is a line and a test here rather than a comment in a file that is gone next week.

```powershell
pwsh tools/gate.ps1 -Root <gate worktree> -Batch b73 -Logs <dir> -Server <ssh alias>      # a batch's gate
pwsh tools/gate.ps1 -Root <gate worktree> -Batch b73b -Logs <dir> -Reach '<regex>' -Skip listeners,budgets,weaker-card   # a follow-up
pwsh tools/gate.ps1 -Root <gate worktree> -Batch b73c -Logs <dir> -Completes <dir>/b73b-gate.verdict.json   # completes a verdict of the same tip (T220)
pwsh tools/after-gate.ps1 -Gate <gate worktree> -Main <primary checkout> -Verdict <dir>/b73-gate.verdict.json -CopyTo <dir> [-Push]
```

## Flags and exit codes

| `tools/gate.ps1` | |
|---|---|
| `-Root <dir>` | the gate worktree; required. It must be **clean at its HEAD**: no tracked change, no untracked file git does not ignore, no unfinished merge, cherry-pick or revert. The verdict names that commit, so a tree that is anything else is refused |
| `-Batch <name>` | names every log and the verdict, `<Logs>/<Batch>-gate.verdict.json`; required |
| `-Logs <dir>` | where everything is kept; required, and outside `-Root` (checked before the directory is made) |
| `-Reach <regex>` | a follow-up: wave one runs `^(<regex>)$`; release keeps the apps' set. CTest's regex: `[0-9]`, never `\d` (refused, exit 2). After the builds, each top-level alternative is counted with `ctest -N -R` in the three wave-one builds, and one that selects no test in any of them is red by its name before a suite runs (T271). Wave one also runs, beside it, the checks every change can fail, and in `msvc-debug` the tools' tests (T235) |
| `-Skip <names>` | any of `linux`, `listeners`, `budgets`, `weaker-card`, `occupancy`, comma-separated or as a list; any other name is refused. `budgets` leaves the occupancy step out too, since it flies only beside them |
| `-Server <ssh alias>` | starts the GPU server leg, detached |
| `-Jobs <n>` | each suite's `tools/dev.ps1 test -Jobs` (default 3) |
| `-Line whole\|split` | the suites' line at the card (T286; [parts and the line](parts-and-the-line.md#the-line-the-gate-runs)). `whole`, the default, is the line every gate before batch 84 ran: the three wave-one suites whole, side by side. `split` moves the off-configurations' device tests to wave two beside release's apps and keeps their other tests in wave one; a preset whose lists cannot be had runs whole. Any other value is refused, exit 2 |
| `-WeakerCard <profile>` | the weaker card's `ENGINE_GFX_TEST_DEVICE` (default `titanxp`) |
| `-MemoryWaitMinutes <n>` | the longest wait for memory before a configure or a build attempt (default 15); a timeout proceeds and is kept in the verdict (`memory_wait_timeouts`) |
| `-EarlySuites` | **off by default** (T400): each wave-one suite starts when its own build is done, beside the builds still to come, not after all three ([below](#the-early-suites-off-by-default)). Without it the gate's order, console and verdict are what they were before the switch. The default is turned only by a later row, after a night's gate has been run with the switch and read |
| `-SuiteSettleSeconds <s>` | under `-EarlySuites` only: how long the suite started last has run before a build's memory check reads the machine (default 120); a parameter for the tests, not for a gate |
| `-PipelineCache` | **off by default** (T292): every suite the gate starts keeps its pipelines in one directory, `<Logs>/<Batch>-pipeline-cache` ([below](#one-pipeline-cache-for-the-gate-off-by-default)). Without it no suite is given the variable, and the console and the verdict say nothing of it |
| `-PipelineCacheFrom <dir>` | under `-PipelineCache` only: the directory an earlier gate left, which this one continues in, for a follow-up. A missing one, one inside `-Root`, or no `-PipelineCache` is refused, exit 2 |
| `-BudgetWaitQuiet <s>` | the frame budgets' `-WaitQuiet`, the longest wait for a quiet machine before each run is flown (default 120) |
| `-BudgetPrevious <dir>` | the binaries `tools/after-gate.ps1 -CopyTo` kept at the last merge: the busy runs' end flight is then a pair against that engine-view ([below](#a-busy-end-flight-judged-by-a-pair)); a folder with no `kept.json`, or whose engine-view is not the bytes it names, flies the end flight alone, as without it, and the console says why |
| `-Completes <verdict>` | a follow-up that completes an earlier verdict of the same tip: it runs no check or suite, only the earned steps that verdict lacks or holds inconclusive, after the release build when one of them flies its binaries (below); no `-Reach` with it, and never the verdict this run would write |
| `-SamplesFrom <dir>` | when `content/samples/Lantern/Lantern.glb` is missing, the entries of `<dir>` are copied into `<Root>/content/samples` (git-ignored) before the budgets: **the one write the gate itself makes inside `-Root`** |

Exit **0** green; **1** red (the summary names every reason); **4** nothing red and a step inconclusive: the budgets over only on a busy machine twice, or a first flight that exits 6 (a run compared with nothing for its session state) whether or not a busy run was flown again, or a step a follow-up `-Skip`s that its earlier verdict holds inconclusive; the summary names every step that is not green or skipped, by state, and `-Completes` completes it; **2** refused, before anything runs:
an unknown `-Skip` name, a `-Root` that is not a git worktree or is not clean at its HEAD (the
refusal lists what is in the way), a `-Logs` inside `-Root`, a `-Completes` verdict that cannot be
completed ([below](#a-follow-up-that-completes-a-verdict)), a `-PipelineCacheFrom` that names no directory, a `-Completes` naming the verdict this run would write (refused before the set-aside below, so that file keeps its name: give the follow-up a `-Batch` of its own). A run that is refused or stops
part-way leaves no verdict of that batch name: the last `<Batch>-gate.verdict.json` in `-Logs` is
renamed `<Batch>-gate.verdict.previous-<stamp>.json` before anything else can fail, so no older
green outlives it where `tools/after-gate.ps1` would read it.

| `tools/after-gate.ps1` | |
|---|---|
| `-Gate <dir>` | the gate worktree; required. Clean at its HEAD (as above), and its HEAD the verdict's commit |
| `-Main <dir>` | the primary checkout; required, on `main`, and an ancestor of the gated tip (or already holding it, a second run) |
| `-Verdict <file>` | the gate's `<batch>-gate.verdict.json`; required, and green |
| `-CopyTo <dir>` | where `build/<Preset>/bin` is copied whole; required. A directory this script wrote before (it holds `.after-gate-copy`) is cleared first; one that holds anything else, or overlaps the gate worktree or main, is refused as a failed step, and nothing in it is touched. Beside the copy, `kept.json`: what the next gate's `-BudgetPrevious` reads |
| `-Install <dir>` | default `<local folder>/bin-interactive` |
| `-Sdk <dir>` | default `<local folder>/sdk/<short sha>` |
| `-Preset <name>` | default `msvc-release` |
| `-Trailer <line>` | appended to the fold's commit message |
| `-Push` | pushes main, and only when every step of the merge before it did what it says; the cost table's step never holds it |

A follow-up's verdict (one with a `reach`) is said first, whatever comes after: the tests each suite
ran and what each alternative of the reach selected in each wave-one build (T271).

Exit **0** every step did what it says; **1** one did not (each named, and `-Push` not taken unless the cost table's step is the only one);
**2** refused, nothing done: no verdict file, a verdict that is not green (the refusal names the red list and every step that is neither green nor skipped, by state), a gate worktree that is not clean or
not at the verdict's commit, a main not on `main`, a main the gated tip does not descend from.

## What it runs

Every step is a process of its own with its whole output in `-Logs`, and the gate starts nothing
through `cmd` or a Unix shell. In order:

1. **The server leg starts first; the Linux leg after the budgets' front flight** (step 2). The
   Linux leg runs the three containers
   (`linux-gcc-release`, `linux-clang-debug`, `linux-clang-minimal`) one after another, beside
   everything after it, and is waited for at the end. The server leg runs on another machine, so it
   loads nothing here the budgets measure; it (`-Server`, `remote-build.ps1
   -Test`) starts detached, writes `<batch>-server.verdict.json` itself when it ends, and never holds
   the gate's verdict: the summary prints its result if it has one, and where to read it if not.
   **It inherits no handle of the gate** (T231). Until 2026-11-25 it was started with its log
   redirected, and a redirect makes Start-Process create the child with handle inheritance on, so
   the leg and the ssh it runs held the launching shell's redirected output, and a shell waiting on
   that redirection waited three hours past a verdict already written (batch 75). A hidden window
   or `-NoNewWindow` changes nothing; on Windows, `Start-GateProcess -Detached` starts a pwsh of its
   own through `Start-Process` with no redirect and no `-NoNewWindow`, which is ShellExecuteEx and
   creates it with inheritance off, and that pwsh starts the leg with the two log files and waits
   for it, so the id the gate prints lives as long as the leg. `tools.gate` holds it: a stub leg
   that sleeps 20 s, started by a launcher whose output is a pipe, and the pipe ends while the stub
   still runs (measured with a 12 s stub: the pipe ended at 3.6 s detached, and at 18.7 s, with the
   stub, started the inheriting `-NoWait` way). The gate's
   last line ends `| verdict written: <file>` and, while the leg runs on, `| the server leg trails
   (<id>), its verdict will be <file>`, so a reader of the output knows the gate is done. WMI's
   `Win32_Process.Create` would detach as well, but its process takes the user's default
   environment rather than the gate's, and a `cmd /c` with redirection would have to quote every
   argument for cmd's metacharacters. On Linux the leg is started as `-NoWait` is. **The id the
   gate prints is the wrapper's**, not the leg's: stopping it leaves the leg and its ssh running
   (stop the process tree); if the wrapper dies, the leg runs on orphaned and the gate's line no
   longer says it trails; and a start that fails inside the wrapper (a log it cannot open) writes
   the error to `<batch>-server.log.err` and exits 1, so no leg runs and none is said to trail. The
   gate's verdict depends on neither: the server's is its own file.
2. **The documentation check and the lint**, then **the release build, the frame budgets alone,
   and the other three Windows builds** (each configured when a preset has no build tree; three
   attempts each, each after the short wait for memory described in
   [how long things take](what-to-run.md#how-long-things-take)). The budgets fly between the
   release build and everything else the gate starts here: the Linux leg, the three builds and the
   suites ([the budgets first](#the-budgets-first-and-carried-by-their-bytes)), and right after them,
   in the same quiet minutes, **the card's occupancy by pass**, a recorded column that decides
   nothing ([below](#the-cards-occupancy-by-pass)). A failed check or
   build runs no suite; the budgets need only the release build.
   **Every attempt is in the verdict** with its exit code and its log (`steps.builds.<preset>`), and
   a build that passed on a retry is named (`passed_on_retry`, `retried_builds`, and its console
   line): still green, never folded into a plain pass.
3. **The suites in two waves**, each through the tree's own `tools/dev.ps1 test -Jobs 3`, the two
   off-configurations with `-SkipInvariantGpu` ([the gate's wall clock](what-to-run.md#the-gates-wall-clock-t77)):
   `msvc-debug`, `msvc-minimal` and `msvc-no-ecs` together, then `msvc-release`'s end-to-end set
   alone. On batch 72 four suites at once put `engine_view`'s long parts past the GPU lock's
   30-minute deadline, twice. `-Reach <regex>` is a follow-up's: wave one runs `^(<regex>)$`, and
   release keeps the apps' set, which is what it is in the gate for. **The reach is CTest's regex,
   which is CMake's and has no `\d`, `\w`, `\s` or `\b`**: a backslash before a letter is that
   letter, so `water\.\d` names a test called `water.d` and selects nothing. Gate b82b was a
   follow-up for the water suite's three parts written that way, ran the tools' tests and no
   water, and was green over a mend none of its Windows suites had run (T270, 2026-12-02; read in
   the verdict's logs before the push). A reach holding one of the four is refused with exit 2
   before anything is made. **One that is well formed and selects nothing is red by its name**
   (T271): after the builds, and before any suite starts, each top-level alternative of the reach
   (split at a `|` outside parentheses and brackets) is listed with `ctest -N -R ^(<alternative>)$`
   in `msvc-debug`, `msvc-minimal` and `msvc-no-ecs` — CTest's own reading, so the regex the count
   is taken by is the one the suites are filtered by — and an alternative that lists no test in any
   of the three (a test renamed, a part count that moved, a typing error) is `reach selects
   nothing: '<alternative>'`, no suite runs, and `suites` is `not run`. A regex CTest cannot
   compile, a ctest that fails or a build tree that names no ctest is `reach not counted`, red the
   same way: a reach the gate could not count is never read as one that ran. The ctest is the one
   the build tree was configured with (its `CMakeCache.txt`'s `CMAKE_CTEST_COMMAND`), since the
   gate's own process has no developer environment. Each `REACH '<alternative>' selects <n> in
   <preset>, ...` line is in the output and the counts in the verdict (`reach_counts`), each
   suite's record says how many tests its kept logs hold beside its filter (`suites.<preset>.tests`),
   and `tools/after-gate.ps1` prints both as it starts, before it reads anything else, so a
   follow-up that ran less than it meant to is seen before the fast-forward. An alternative that
   exists only where a capability is on still counts where it exists (below, "Known limits").
   **Beside the reach, wave one runs the checks every change can fail** (T235): in each of the
   three presets the set every `tools/dev.ps1 test -Affected` selects whatever changed (the lint,
   the licences, `docs_check`, `structure_check`, `build.shader_pool`; read from
   `tools/lib/Affected.psm1`, so the two lists are one), and in `msvc-debug` the tools' own tests
   that open no device (`ctest -N -R ^tools\. -LE gpu`), less `tools.gate_scenarios` and
   `tools.game_sdk_refusals`. Batch 76's
   second gate was a follow-up whose reach was `engine_view`'s parts over a mend that also added two
   sentences to a page: no Windows suite ran `structure_check`, the three Linux containers (which
   run everything) failed on it alone, and a third gate was run for a 480-byte raise file. The
   tools' tests run in one preset because a script is the same in every configuration; on gate
   b82 they were 1 to 267 s each, 740 to 990 s of CPU a preset beside the suites' device tests,
   which is why `tools.gate_scenarios` (7 to 15 minutes of the gate's own scripts) is left out: a
   follow-up that touches the gate names it in its reach. `tools.game_sdk_refusals` (about six
   minutes, T489) is left out as well: a follow-up that touches the SDK's exporter names it in its
   reach. `REACH adds in <preset>: <n> tests` says
   what was added and the verdict keeps the names (`reach_added`); a list ctest could not give is
   `reach not counted`, red, as above.
   **`-Line split` moves the off-configurations' device tests to wave two** (T286): before wave one,
   `msvc-minimal`'s and `msvc-no-ecs`'s tests under the suite's filter are listed with their build
   trees' ctest (`-L ^gpu$` less `-L ^config_invariant$`, which run with no driver there), and each
   suite runs as two halves of names: everything else in wave one beside `msvc-debug`'s whole
   suite, the device tests in wave two beside release's apps (`LINE <preset> split: ...`). The
   device half's console, holds and kept logs carry the tag `device`, and its record completes the
   one its first half began: one `suites.<preset>` whose filter is the two halves' joined by ` ; `,
   whose logs and second looks are both halves', and which is red when either half is or when the
   device half kept no CTest log of its own (no verdict, as for a whole suite). A preset
   whose tests cannot be listed, whose halves' filter would be past 24,000 characters, or whose
   filter lists no test there runs whole in wave one (`LINE <preset> runs whole in wave one: <why>`),
   and the verdict keeps each preset's counts and fall-back (`line`, `split`). Why this line and not
   another is [parts and the line](parts-and-the-line.md#the-line-the-gate-runs).
4. **Second looks, once and alone, after the whole wave has ended**: a test that gave up waiting for
   the card (exit 75) runs again by name, and `engine_editor` does when it is a suite's only failure
   (its end-to-end cases depend on which window the desktop has in front, A40). Nothing else is run
   again: a failure is a verdict. Each second look is named in the suite's line and the verdict file.
   **A second look carries its run's tag** (T291, 2026-12-16): wave one's console, holds and kept
   logs are `<batch>-<preset>-rerun-<name>`, the weaker card's `weaker-card-rerun-<name>` and the
   device half's `device-rerun-<name>`. Until T291 every one was `rerun-<name>`, so a part that gave
   up in wave one and again as the weaker card left one console, the second's, and one holds log
   holding both, and the costs `tools/after-gate.ps1` reads from wave one's holds could be the weaker
   card's. The suite's `rerun_logs` (and `weaker_card.rerun_logs`) names each second look by its
   test, status, exit, tag, console, holds and kept logs; `reruns` keeps its `<name>: <status>` lines.
5. **Only when every suite is green**: the listener check and the weaker card's
   leg (the renderer's parts, `water`'s, `water_live.gpu`, `scene_collision.gpu` and `engine_cli.gpu`
   as a Titan Xp, T162; the two device parts since batch 87, W295; its console, holds
   and kept logs are tagged `weaker-card`: until batch 84 they had the suite's own names, so gate
   b83's leg overwrote wave one's `msvc-debug` console and appended its holds to wave one's); between the two,
   **whatever the suites did**, the budgets' runs that the front flight found over only on a busy
   machine, flown once more. `-Skip` leaves the listener check, the budgets, the weaker card or the
   Linux leg out by name, and the summary says what was skipped. Each that fails
   is red by its name (`listeners`, `budgets`, `weaker card msvc-debug`). **The budgets have three
   states** (T220): `tools/frame-budget.ps1 -WaitQuiet <-BudgetWaitQuiet> -Out <Logs>/<batch>-budgets-1`,
   flown at the front (step 2),
   exits 0 (green), 1 (a run over on a quiet machine, a failed run: red), 4 (over only on a busy
   machine) or 6 (a run compared with nothing for its session state: inconclusive). On a 4 the runs
   its `report.json` holds busy are flown **once more, by themselves**, here at the end (`-Run <ids>`, into
   `-budgets-2`): within budget then is green, busy again (4 or 6) is **inconclusive**, over on a
   quiet machine is red. A 4 whose report names no busy run is red (the code and the report
   disagree). A quiet over is never flown again: a check is not retried into passing. Every flight
   is in the verdict (`budgets.flights`). The frame thread's `cpu_ms` median is judged whole; each
   run's line also says the flight's slow share and its two modes' medians, which decide nothing
   (T221: a judge by the fast mode alone was tried and refused as a check made weaker;
   [bench](../subsystems/bench.md), "The frame thread's two modes"). Each flight's frame thread is
   pinned to one logical CPU by `tools/frame-budget.ps1` (`-FrameCpu auto`), which takes the slow
   mode out of what is measured; a pin that cannot be applied or does not hold makes the run busy,
   flown again like any busy run ([bench](../subsystems/bench.md), "The frame thread pinned").
6. **The integrity read, the litter check, the tree check, the summary**, and
   `<batch>-gate.verdict.json`: green, the tip it judged, each leg's verdict, every build attempt,
   every second look, every fault, and **each step's state and source** (`states`, `sources`,
   `inconclusive`): `checks`, `builds`, `suites`, `integrity`, `tree`, `listeners`, `budgets`,
   `weaker-card` and `linux`, each `green`, `red`, `inconclusive`, `skipped` (by `-Skip`) or
   `not run` (not earned). The Linux leg, which runs beside everything, is red or green by what it
   did even when the suites are red, and `not run` only when it did not run. The verdict is green
   only when every state is green or skipped.

## The early suites, off by default

`msvc-debug`'s suite is the longest thing in a gate, and it waits, built and ready, for two builds it
does not use. In four gates read on 2026-12-22 it stood ready for 14.3, 17.2, 14.7 and
14.2 minutes before wave one began; in the one read closest, the wave was `msvc-debug`'s 7,221 s
with the two off-configurations' halves done in 872 s and 2,683 s beside it, so the wave ends when
that one suite does. `-EarlySuites` (T400) starts each wave-one suite when its own build is done.
**It is off by default**: no gate has run it yet (2026-12-22), and a later row turns the default once
a night's gate has been run with it and read. Everything in this section but the build trees' item is
the switch's; a gate without it writes none of these lines and none of these fields.

step | without the switch | with `-EarlySuites`
---|---|---
documentation check, lint, release build, budgets, occupancy | one after another, first | the same: nothing else of the gate's runs on this machine beside them
Linux leg | after the occupancy | the same
builds of `msvc-debug`, `msvc-minimal`, `msvc-no-ecs` | in that order, each when the one before it has ended, each attempt behind its memory check | the same
`msvc-debug`'s suite | when all three builds are done | when `msvc-debug`'s build is done
`msvc-minimal`'s and `msvc-no-ecs`'s suites (under `-Line split`, their halves that need no driver, listed then) | when all three builds are done | each when its own build is done
wave one's second looks | when every suite of the wave has ended | the same
wave two, with `-Line split`'s device halves | after wave one's second looks | the same
listener check, budgets' busy runs, weaker card | after wave two | the same

- **The saving is an upper figure**: 14 to 17 minutes is how long the suite waited, not how much
  sooner a gate ends. One build at a time and the Linux leg run beside the suite's first minutes, and
  they slow it by an amount nobody has measured. The verdict holds what is needed to read it: when
  each build ended (`steps.builds.<preset>.ended`) and when each suite started
  (`suites.<preset>.started`). `WAVE 1 start` is stamped with its first suite's start, so the wave's
  span is still start to end, and now holds the later builds: the line is printed below their lines
  with an earlier time, and the steps' minutes no longer add up to the gate's.
- **A later build that fails is red as it was** (`build <preset>`), and the console says which. The
  gate ends no process, so a suite already begun runs to its end, second looks included, and its
  record is in `suites`; no other suite starts, wave two and what only green suites earn are not run,
  and the builds left are still made, since one gate reports everything. `states.suites` reads
  `not run`, as after any failed build: the set did not run, whatever one suite of it said. Under
  `-Line split` a first half whose device half will now never run is recorded as not ok
  (`suites.<preset>.device_half` is `not run`). The price
  is that such a gate ends when `msvc-debug`'s suite does, not minutes after the build.
- **The memory check stands before every build attempt**, a suite running or not. It refuses nothing:
  it waits up to `-MemoryWaitMinutes`, then goes on and says so. With a suite's processes resident it
  may wait where it would not without the switch, so the verdict keeps each check (`memory_checks`: before what,
  when it ended, how long it waited, the two figures it saw, whether it timed out, and
  `suite_running_s`, how long the suite started last had been running, null with none running).
- **A check that would come within 120 s of a suite's start is taken at the end of that time**
  (`$SuiteSettleSeconds` in the script; the console's `MEMORY-SETTLE` line). The check before
  `msvc-minimal`'s build would otherwise come within a second of `msvc-debug`'s suite being started and
  read the machine without it; after two minutes the suite's first tests have started and hold their
  memory. The time comes before the check's own wait and is no part of it, and a suite that has ended
  is not waited for. It holds back the two later builds and their suites, up to two minutes each, and
  not `msvc-debug`'s suite, so it costs the gate nothing while that suite is the wave's longest. 120 s
  is a choice, not a measurement: a test that takes its memory later is not seen.
- **Each suite reads its own build tree, with the switch or without.** Two tools' tests read whichever
  preset's tree was newest, which beside a build can be one half written: `tools.e10_harness` copied
  the newest programs under `build/*/bin`, and `tools.generate` read the newest generated
  `provenance.schema.json`. CTest now names its own preset's tree to both (`-BuildDir`), and a tree
  without the files is a skip that says so, never another tree's. Run by hand without it, each takes
  the newest as before.
- **With `-Reach` the switch changes nothing**, and the gate says so in one line: all three builds, the
  reach counted in each, then the suites, and none of the fields above. An alternative that selects
  nothing in any of them is red before a suite starts ([above](#what-it-runs)), and that takes all
  three build trees; a follow-up's three builds took 0.7 and 2.4 minutes in the two read, so there is
  little to win. With `-Completes`, which runs no suite, it changes nothing either.
- **A gate that stops part-way waits for what it started**, between the first of the three builds and
  the end of wave two. On an error of the script or Ctrl+C it names each suite still running, and the
  Linux leg, with its process id, waits for each and writes no verdict (`Wait-GateLeftovers`); the
  error itself is printed last, after the wait. A gate that stops elsewhere, one without the switch, and
  one whose own process is ended from outside say nothing, and what they had started runs out by itself;
  with the switch that can be a suite while the builds are still going. The ids are in the console's
  `SUITE <preset> started (<id>)` lines. **With the switch or without, a gate stopped by Ctrl+C can
  exit 0**, which is what PowerShell documents for a script run with `-File`: a gate is green by its
  verdict file, and a stopped one has written none.

## One pipeline cache for the gate, off by default

A gate's second suite finds a pipeline the first one compiled only while the driver's own disk cache
still holds it, and the driver drops files between suites
([what asks for them](a-runs-pipeline-cache.md#what-asks-for-them)). `-PipelineCache` (T292) names one
directory for the whole gate. **It is off by default**: two follow-up gates have run it
([2026-12-25](a-runs-pipeline-cache.md#flown-twice)), no whole gate has, and what it saves is not shown.

- **Every suite gets the same directory**, `<Logs>/<Batch>-pipeline-cache`, as
  `ENGINE_TEST_PIPELINE_CACHE` in its environment: both waves' suites, either half of the split line, a
  part run again alone, the weaker card's set. Only `Start-DevTest` sets it, so the budgets, the
  occupancy, the listener check, the containers and the server leg are what they were. Each test
  executable has a directory of its own inside.
- **It stands beside the logs**, never in the gate worktree. Do not put `-Logs` under the system temp
  directory, which Windows sweeps; the gate does not check.
- **A follow-up continues in the first gate's directory** with `-PipelineCache -PipelineCacheFrom <dir>`.
  One that is not there is refused rather than made: an empty one would compile everything again and
  look like the switch doing nothing. A gate run again under the same `-Batch` and `-Logs` goes on in
  its own earlier directory; `bytes_at_start` says so.
- **The verdict holds what was left** (`pipeline_cache`): `directory`, `bytes_at_start`, `bytes` (every
  file under it, at the gate's end), `files` (the cache files, one a test executable), `part_files`
  (what a process left beside a file another one had written meanwhile: `<file>.part-` and 27
  hexadecimal digits) and `not_read`, why it could not be read whole, empty when it was. **It is
  information**: it has no state, turns nothing red, and `-Completes` does not fold it. A part left is
  not a fault by itself: the last two processes of one executable can end together, and the next device
  to open the file would merge it.
- **The coordinator removes the directory, after the merge**, once no follow-up can want it; the gate and
  `tools/after-gate.ps1` never do. It has to go because a cache file never drops an old entry (roadmap
  T305): carried from merge to merge it would only grow, and every test process reads its file whole.

## A follow-up that completes a verdict

Batch 73's two follow-up gates were green in everything but the frame budgets, which exited 4 while
another project's build ran (2026-11-23); flying them again meant the whole release set again, and
`after-gate.ps1` took only a green verdict, so the merge was taken by hand. `-Completes <verdict>`
is the form for that:

- It names an earlier verdict of **the same HEAD on a clean tree**: refused (exit 2) when the
  verdict is for another commit, when its tree changed or gained litter while it ran, when it
  records no step states (a verdict from before T220), and when the tree is not clean now (as any
  gate). Nothing folds across two HEADs or a dirty tree.
- **A red step is a verdict**: a verdict holding any step red, or whose own `red` or `no_verdict`
  list is not empty, is refused, whatever the step, so a budget over on a quiet machine stays red
  and no follow-up turns it green. Its checks, builds,
  suites, integrity and tree must be green, since a follow-up runs none of them.
- It runs only the earned steps (`listeners`, `budgets`, `weaker-card`, `linux`) the verdict holds
  inconclusive, not run, skipped or lacks, less what its own `-Skip` names, and is refused when that
  leaves nothing. A step it `-Skip`s keeps an earlier `inconclusive` (never promoted, so the folded
  verdict exits 4) and is otherwise recorded `skipped`, from this run, as a plain gate records a
  skipped step. A step it runs that comes back red makes the folded verdict red (exit 1), and
  `after-gate.ps1` refuses it.
- **It flies the tip's binaries, and proves it**: before the first step that runs a release binary
  (the listener check, the budgets) it runs the release build the plain gate runs
  (`tools/dev.ps1 build -Preset msvc-release`, configured if need be, three attempts), a no-op when
  `build/msvc-release` is current and a rebuild of this commit when it is not (a gate worktree moved
  to another tip, built and moved back passes the HEAD check, and nothing else would see it). The
  build is in the verdict (`steps.follow_up_build`) and in `builds`' sources; a build that fails is
  red (`build msvc-release`, exit 1) and nothing earned is flown over what it left. The weaker
  card's leg builds through `tools/dev.ps1 test` and the Linux leg in its containers, as in a plain
  gate. Its order is a plain gate's: the release build, the budgets (carried or flown), the Linux
  leg, the listener check, the budgets' busy runs again, the weaker card.
- It writes one **folded verdict** under its own batch name: the earlier verdict's record of what it
  does not run again, this run's of what it does, `completes` naming the earlier file, the earlier
  verdict's `reach` (its suites ran under it, and the start line says so), and
  `sources.<step>`, a list of `{verdict, batch, started, ended}` for each step (integrity and tree
  name both runs, since both read their own logs and tree). It is green only when every step is.
  `tools/after-gate.ps1` reads it like any other and prints where each step came from; it refuses an
  inconclusive one and names what `-Completes` can complete.

## The budgets first, and carried by their bytes

Until batch 81 the budgets flew last, once every suite was green (T252, the owner, 2026-11-30: one
shared machine has no quiet hour to count on). A batch's gate reached them three hours in, and a
follow-up reached them by day: batch 80's first gate (05:32) went red in one suite and never flew
them, and its follow-up flew them at 09:58 beside another project's build, twice inconclusive. Now:

- **They fly first**: the documentation check and the lint, the release build, then the budgets
  with nothing else of the gate's running (the server leg runs on another machine), and only then
  the Linux leg, the other three builds and the suites. That is the quietest ten minutes a batch's
  night has.
- **A red at the front stops nothing.** The suites, the listener check and the weaker card run as
  they would have, so one gate reports everything, and the verdict is what it would have been: red,
  with `budgets` among its reasons. Ending the gate there was the other choice, and it would leave a
  batch with a red budget not knowing whether its suites pass, which is the next thing the
  coordinator needs to decide what to drop; a red budget is a merge the owner takes by hand, never
  one a script turns, so nothing is saved by stopping.
- **A front flight refused a verdict for a busy machine** (exit 4, or 6, with busy runs in its
  report) flies those runs once more, by themselves, at the step's old place: after the waves and
  the listener check, before the weaker card, **whatever the suites did**, since they need only the
  release binary the front flew. That end flight waits for the Linux leg to end first, in a gate and
  in a `-Completes` alike, so that no container of the gate's own runs beside it (a cold container
  build runs for hours, and a `-Completes` starts the leg just before). The verdict's `budgets.flights` hold each flight's `at` (`front`,
  `end`), runs, exit, output and times, and `budgets.rests_on` says which flights the state rests
  on: `front`, `front` and `end` (the busy runs on the end flight, the rest on the front one), or
  `carried`.
- **Carried by bytes.** `budgets.inputs` records a SHA-256 of everything a flight is a function of
  (`Get-BudgetInputs`, `tools/lib/Gate.psm1`): the release `engine-view` and every library beside
  it, each read past its build stamp ("What the bytes are in practice", below); the budget file less its `occupancy` list (the occupancy step's, which decides nothing, so an
  edit to it voids no carry; keyed by the rest as compact JSON); the judge (`tools/frame-budget.ps1`, `tools/lib/FrameBudget.psm1`, and the
  watts sampler it imports, `tools/lib/BoardPower.psm1`, whose report column is in a verdict); each
  run's scene and camera path and every file a scene names, followed through the JSON and glTF
  files it reaches (a string that resolves to a file from the naming file's folder); a run's
  `prepare` tool; and the adapter and driver `nvidia-smi` names, with the Windows session's state
  (locked or unlocked, a `LogonUI` process as `foundation/bench` reads it), which selects the
  budget rows a run is judged by ([bench](../subsystems/bench.md)). Keys are paths under the gate
  worktree, so its own path is in no key, and since T315 a release app's PDB record does not name
  it either (an included header's `__FILE__` still can: "What the bytes are in practice", below).
  Before it flies, a gate
  or a `-Completes` looks through every `*-gate.verdict*.json` in its `-Logs` (and the verdict
  `-Completes` names) for the newest whose budgets were **decided** over the same digest, and
  carries that state: nothing is flown, `budgets.carried_from` and `sources.budgets` name the
  verdict it rests on (through a chain of carries, the one that flew; a re-gate of the same
  `-Batch` names the earlier verdict by the name it was set aside under), the console says
  `BUDGETS CARRIED from`, and `tools/after-gate.ps1` says it too. Green and red are carried alike:
  a quiet over is a verdict of those bytes, and flying them again would retry a check into passing.
  So **only a quiet over is a red to carry**: `frame-budget.ps1`'s exit 1 also covers a run that
  failed (engine-view exited non-zero, a prepare failed, no output, a lock wait that ran out) and a
  malformed one, and a red flight whose `report.json` holds any run neither `pass` nor `over`, or
  that left no readable report, is marked not carryable (`Get-BudgetRedWhy`), so a gate of the same
  bytes flies it again. When decided verdicts of one digest disagree, the newest red stands over
  any green, older or newer: a later green of the same bytes never replaces a quiet over. An
  inconclusive is not carried; it is flown. A digest over a missing `engine-view` or budget file
  is not one to carry by (`carryable` false, with why), and neither is one whose inputs changed
  between the start of its flights and their end. That includes **the first verdict of a fresh
  gate tree** wherever a run's `prepare` writes its kit during the flight (static-world's
  `kit/*.gltf`): the digest before the flight lacks the kit and the one after has it, so that
  verdict carries nothing; the persistent gate tree keeps its kit, and its later verdicts carry.
- **What the bytes are in practice** (roadmap T258). Every app links the build stamp
  (`cmake/EngineBuildStamp.cmake`), the commit it was built from, and until batch 87 MSVC linked
  each release app incrementally with a time stamp and a PDB signature of its own, so a release
  `engine-view` of another commit was never the same bytes and a carry happened only between two
  gates of the same tip. Batch 86 met the cost: its follow-up after a mend to one tools test flew
  the budgets again, because the stamp's commit had moved `engine-view`'s bytes. Now a follow-up
  whose mend touches no engine source carries, by three pieces that each do one thing:
  - **The stamp keeps out of the code.** Its bytes are a section of their own, `.stamp`, 48 bytes
    whatever the commit (a dirty byte, then the commit), read at run time through a volatile access
    (`cmake/WriteBuildStamp.cmake`), so a commit moves those bytes and no instruction, offset or
    other section.
  - **An app's optimized link is whole**: `/INCREMENTAL:NO`, through the stamp library's usage
    requirements, so on every MSVC configuration but Debug it reaches exactly the apps and no test
    executable. An incremental link patches the last image in place, so its layout depends on what
    was linked before; a whole link lays one tree's image out the same every time, and two links
    differ only in the time stamp and the PDB signature, which the digest reads past. `/Brepro`
    was tried first and left out: two `/Brepro` links of one tree still differed in exactly those
    fields and its hash record (its hash reads more than the image; the PDB is the likely input),
    so it bought nothing.
  - **The digest reads past the stamp** (`Get-BinaryDigest`, `tools/lib/Gate.psm1`): a PE image is
    hashed with the `.stamp` section's 48 bytes zeroed, and with what the linker derives from the
    whole image, so moves with the stamp: the COFF time stamp, the checksum, each debug entry's time
    stamp, the CodeView GUID and age, a reproducible link's 32-byte hash, and the export and
    resource directories' time stamps, each found through the image's own tables and checked to lie
    inside the file. The code, the data, the imports, the PDB's name, the stamp section's padding
    and every other byte are hashed as they are, so a change to one engine source is another
    digest. An image whose stamp is
    not one `.stamp` section of exactly 48 bytes, or whose headers do not hold their own tables, is
    hashed as it is, and so is a file that is no PE image (an ELF, a stand-in): what is skipped
    never grows past what the build stamp writes. The budgets fly on Windows.

  Shown on 2026-12-06 in one worktree's `msvc-release` (`engine-view.exe`, 69,080,064 bytes; the
  incremental link had made it 85.4 MB): two whole links of one commit differed in five bytes (the
  COFF time stamp, three debug entries' time stamps, the CodeView age; the PDB was reused, so its
  GUID stayed), a build two commits on that changed only scripts, tests and pages differed in
  those and the stamp's 40 bytes, and all three had one digest, as did `engine-content.exe`'s.
  The stand-in cases in `tools.gate` hold the same three promises over images written by the test.

  **An app names its PDB by file name** (roadmap T315), so that another worktree of one commit can
  give the same digest. MSVC's linker writes the PDB's absolute path into the image by default,
  which named the worktree in bytes the digest hashes. The stamp library's usage requirements now
  add `/PDBALTPATH:%_PDB%` beside `/INCREMENTAL:NO`: it changes what the image says and not where
  the PDB is written ([the linker's page](https://learn.microsoft.com/en-us/cpp/build/reference/pdbaltpath-use-alternate-pdb-path)),
  and the debuggers find the PDB beside the executable
  ([platform](../subsystems/platform.md#every-fatal-fault-prints-one-line), "Resolving a line").
  The digest was not taught to skip the path instead, because a skipped run is a byte no digest
  watches, and the path also went out in every packaged `engine-view`. `engine_content`'s
  `pdb_name_tests.cpp` reads the name back from the linked app, in `msvc-release` at the merge, and
  a case in `tools.gate` holds the digest's half over stand-in images: one digest where the two name
  their PDB alike, two where each names its own path. No case links two real trees.

  *What this does not cover.* **An image still names checkouts through `__FILE__`**, which kept
  assertions and log lines hold, the engine's and the fetched libraries'. With the compiler cache on,
  a compiled source's name is relative to the build directory, the same in every worktree; a file
  reached by `#include` keeps its absolute path, and a cached object keeps the path of the checkout
  that compiled it first ([the caveat](local-linux.md#the-windows-half)). Read on 2026-12-22 in the
  bytes of a worktree's `msvc-release` `engine-view.exe` built with the cache on: 130 relative names
  and no header among them, and the containers' headers, `domain/gfx/pipeline.h` and files of SDL3,
  flecs and Tracy under the absolute paths of at least seven checkouts. So two worktrees of one
  commit give one digest only when both linked the same cached objects; an object with such a name
  compiled afresh in one of them parts them, and so does a checkout built without the cache. With
  the cache off every such name is absolute.

  The option reaches the apps' optimized MSVC links and nothing else. Debug links, test and bench
  executables, host tools and game modules keep the full path. The digest also covers every library
  beside `engine-view` in `bin/`: there is none today, and one built there would carry its PDB's
  path until it is given the option too. **The digest of every release app moves once, at the merge
  that brings this in**: the record is shorter, so its bytes and what follows it in its section are
  different, no earlier verdict's digest matches, and that gate flies its budgets.

  What a binary tells of its commit is unchanged: `engine-view --version`, the report's `build`,
  the crash record and every other app's `--version` read the stamp as before, and the verdict's
  `budgets.inputs.stamps` names the commit each binary of the digest was built from (outside the
  digest), so a carried verdict says which commit's binary flew; the console's `BUDGETS CARRIED`
  line says both. **The carry is not weakened**: a quiet over and a pair's `pair-over` are carried
  exactly as before; only which bytes count as the same binary changed. A follow-up flown in the
  other session state (locked or unlocked) still flies, since the state is in the digest: batch
  86's two verdicts differed there too (`session locked`, then `unlocked`), so that follow-up would
  have flown under this rule as well.

### A busy end flight judged by a pair

**In use from batch 87's gate: the owner accepted
[ADR-0085](../adr/0085-a-busy-budget-run-is-judged-by-a-pair.md) on 2026-12-06, as written**, and a
gate without `-BudgetPrevious` behaves exactly as before (the scenarios hold every earlier case).

A run over its budget only on a busy machine was inconclusive twice over (exit 4 at the front, 4
again at the end) and waited for a quiet machine nobody can promise (T253, the owner, 2026-11-30).
With `-BudgetPrevious <dir>` the end flight is a **pair**: `tools/frame-budget.ps1 -Run <the busy
runs> -Previous <dir>` flies each run five times, one unjudged warm-up flight of the previous gated
binary (its first flight from the kept folder, whose driver cache is cold) and then the previous
binary and the tip in the order previous, tip, tip, previous, one GPU lock a flight, all with the
tree's `ddc` named, and judges each line the tip is over its limit on side by side against the
budget file's `tolerance.pair` floor ([bench](../subsystems/bench.md#a-busy-flight-judged-by-a-pair)
has the rule and the floor's measurement). The step's states follow from the end flight's exit as
before: a run the pair completes (`paired`) is green, one a steady pair finds dearer than the floor
(`pair-over`) is red, and everything else is inconclusive: an unsteady pair, **a CPU line or a p99,
which the floor does not hold** (the frame thread's median moved by up to 21 % between two sides of
one binary on the floor's night, so a pair cannot tell a regression from others' CPU), and a run
whose chain has ended (below). **A tip flight over on a quiet machine is red whatever the pair
says**: the absolute budgets stay what a quiet flight is held to.

The verdict's `budgets` gains `paired_against` (the folder, commit, batch, engine-view SHA-256 and
that binary's own chains), `paired_runs`, `pair_lines` (every side-by-side row of the end flight,
a CPU line's and a p99's included, with its difference and its floor or none: information for
whoever decides an inconclusive run, deciding nothing), and, when a pair completed a run and the
step is green, `rests_on` `front, end, pair` and `pair_chains`: for each run a pair completed, one
more than the previous binary's chain for it. `tools/after-gate.ps1` keeps the chains in
`kept.json`, and **a chain has an end**: a run whose previous binary's chain has reached the budget
file's `tolerance.pair.chain_most` (3) is not paired again, so its busy over stays inconclusive,
saying the chain's length and that it needs a flight that passes by itself; a run that passes by a
flight of its own is not named, which is its chain back at zero. A previous binary whose kept
budgets were not green (a merge past an inconclusive or red step by hand), or whose `kept.json`
lacks a field, is no reference: the end flight flies alone and the console says why.

**A pair's red is carried as a quiet over is.** `Get-BudgetRedWhy` keeps a `pair-over` carryable,
and the verdict records `red_by_pair` (the runs and the SHA-256 of the binary they were flown
against) when the end flight's red rests on a pair and no quiet over; `Find-BudgetCarry -KeptSha`
passes such a red over only for a gate that pairs against a binary of another SHA-256, so a gate of
the same bytes against the same kept binary, or against none, carries the red and flies nothing.
The front flight stays a flight of the tip alone: a pair costs five flights a run, and only the
busy runs pay it.
## The card's occupancy by pass

Right after the budgets' front step, flown or carried, the gate flies the budget file's `occupancy`
scene under the profiler and records how much of each pass the card works and how much it waits
(roadmap T260). The step decides nothing unless the flight's budget entry sets limits. What flies,
the limit per pass, the pair flown on an over and what the owner decides about it are on
[a page of their own](gate-occupancy.md).

## Verdicts that cannot lie

Each rule is held by a case of `tools/gate.Tests.ps1`, which runs the real script over a throwaway
repository whose `tools/` are stand-ins:

- **A suite's verdict is read from the CTest logs it kept**, never from a console. `tools/dev.ps1`
  keeps each pass's `LastTest.log` under a name of its own (`tools/lib/CTestLogs.psm1`); the gate
  copies the ones a run added into `-Logs` and reads them record by record (`tools/lib/Gate.psm1`).
  A console that said "100% tests passed" over a failed record is red, and so is a run whose exit
  code its own logs do not explain: an 8 or a 1 over passed records, a 1 with no log, and **a 75
  whose logs hold no record that gave up waiting for the card** (`dev.ps1` exits 75 for any skipped
  test, and a skipped record whose give-up line is missing reads as passed below, so a 75 taken on
  trust would be a test that never ran read as a pass). b71's weaker-card leg read "NO VERDICT"
  beside a green run because a `*>` in the gate's own process caught `dev.ps1`'s one line and none
  of CTest's.
- **CTest's footer is not a verdict for a skipped test**: CTest writes "Test Passed." for a test its
  console calls ***Skipped (2026-11-21). A record that says "gave up waiting for the GPU lock" and
  carries no doctest summary reads as gave-up whatever its footer says.
- **The footer has two spellings**: a test judged by its exit code ends "Test Passed." or "Test
  Failed.", and one judged by a regular expression (`PASS_REGULAR_EXPRESSION`: the four hosts'
  `.generators` tests) ends "Test Pass Reason:" or "Test Fail Reason:" with the reason on the next
  line, and never the first form. The read knows both. Batch 73's first gate knew one, and called
  those four tests cut off in three suites that had passed them (2026-11-23).
- **A leg that left no verdict fails the summary**: a suite that kept no CTest log, a Linux leg that
  did not finish its verdict file (one that died part-way never writes `done`; a half-written file
  reads as none) or reported other than three containers (`Read-LegVerdict`). A container is green
  only on exit 0 with CTest's own "0 tests failed out of N", N above none, in its transcript.
- **The integrity read**, over every kept log in the order written: a record that gave up with no
  summary needs a later record of the same test in the same preset with a verdict of its own; a
  `[doctest] test cases: 0` record is a fault except the three that are so by design
  (`engine_cli.npc_replay` in `msvc-minimal` and `msvc-no-ecs`, `engine_view.frame_loop` in
  `msvc-minimal`); a record cut off before its footer is a fault.
- **The verdict's commit is the tree it tested.** The gate refuses a `-Root` that is not clean at
  its HEAD, and at the end a tracked file changed, a merge begun or HEAD moved during the run is
  red (`tree changed`); `tools/after-gate.ps1` refuses a gate worktree that is not clean or not at
  the verdict's commit. Before this, a tracked change or an unfinished merge in the gate worktree
  was invisible to both scripts and "green at `<tip>`" could name a commit whose tree it did not
  test; the primary checkout stood in exactly that state (two unmerged pages) on the morning of
  batch 73.
- **The gate worktree gains nothing**: its root's entries and its untracked files are listed before
  and after, and anything new other than `build/` and `ddc/` is named as LITTER and fails the gate.
  A `git status` that fails is a fault (the tree could not be read), never an empty list.
  Batch 72's gate left a file named `$null` at the gate worktree's root once. No line of that
  batch's scripts writes one (every `2>$null` in them, and in `tools/`, is PowerShell's own, in a
  PowerShell process); their logs say the worktree was clean at 14:24 on 2026-11-22, so it came
  after: from a step running with the worktree as its directory (the after-step's SDK export ran
  there then, and every `tools.*` test runs with the source root as its working directory) or from
  a command typed in another shell (`>$null` in `cmd`, or `>\$null` in bash, makes exactly that
  file). Now it is caught, by name, on the gate that makes it, and the SDK export runs elsewhere
  (below).

## After the gate

`tools/after-gate.ps1` refuses (exit 2) as the table says. Then main is fast-forwarded (never a
merge commit), the release binaries are copied out whole (the next batch's "main" side of a pair,
into a `-CopyTo` that holds this copy and nothing older, with `kept.json` beside it: the commit,
the batch, the verdict's file name (no path of the machine), the engine-view's SHA-256 and the verdict's budgets, their state,
`rests_on` and `pair_chains`, which the next gate's `-BudgetPrevious` checks the bytes against and
reads the chains from, and the verdict's occupancy column, its `recorded` and `state` (`not in the
verdict` when it holds none), which the occupancy pair reads (T328), `KEPT` on the console), installed into the local folder's
`bin-interactive` (a file in use by a running session is reported as NOT INSTALLED and left;
nothing is forced and no process is stopped; each installed file is compared with its source by
hash), the SDK is exported from the gate worktree **with `<verdict's folder>/<batch>-sdk-export.cwd`
as its working directory**, never the gate worktree (whatever a relative write of it leaves is
named there and joins no gate's baseline), and the structure raises are folded on main with
`tools/structure-check.ps1 -Rebaseline` and committed. **Then the cost table** (T250): every parted
test's rows of `cmake/test-costs.txt` are written from the verdict's `msvc-debug` logs, **its second
looks included** (`tools/test-costs.ps1 -Log <the suite's and each look's log> -Tests <the parted
tests> -BuildDir <gate>/build/msvc-debug`): a part that gave up waiting for the card left no case in
the suite's own log, and batch 82's ledger, done by hand from that log alone, lost 29 files. A test
is written only when every one of its parts has a record with a doctest summary in those logs, so
a follow-up rewrites the parted tests it ran whole and keeps every other row. The new table is
first held to the configure's own refusal (`test-costs.ps1 -Predict -Budget <ENGINE_TEST_WORK_TIMEOUT_S>`,
[parts dealt by cost](what-to-run.md#parts-dealt-by-cost)): within it, it is committed on main
(`Gate <batch>'s test costs: ...`); past it, main keeps its table, the new one stays beside the
verdict as `<batch>-test-costs.txt`, the `OVER` line names the count of parts that fits, and the
step fails, because a committed table a configure refuses would stop every configure of main until
someone raised the PARTS ([a part's work budget, and wave one's line](parts-and-the-line.md)). A
table main holds a change of its own to is refused and left as it is, and a cost commit the
repository refuses puts main's table back as HEAD has it. **It pushes only with `-Push`, and only
when every step of the merge before it did what it says.** The cost table's step is not one of
them: whatever fails there leaves main's table as the gate tested it, so main is the merge either
way, and the step's failure is named and exits 1 without holding the push (the first refreshed
table was expected to be refused, with the renderer's parts a second under the budget at batch 83's
base).

## The two CTest tests

`tools/gate.Tests.ps1 -Part unit` is CTest `tools.gate`, in every configuration: the module's
functions over fixture logs and verdict files, and the refusal that starts one process (2.4 s on
the run that mended it). `-Part scenarios` is `tools.gate_scenarios`, registered in `msvc-debug`
only (`cmake/EngineTesting.cmake`): the scripts are the same in every configuration, and the
scenarios are the time — eleven gate runs over the stand-in repository (each a few dozen pwsh
processes), eight refusals and eleven after-gate runs: 228 s on 2026-11-23 with T220's four runs
(127 s and 202 s before them), the machine shared with other rows' builds each time; T252 added
six gate runs over a stand-in tree of their own that holds a budget file and its scene (the order,
a red at the front, a carry, a changed binary, a changed input, a carry into `-Completes`) and one
after-gate run, and the whole part took 653 s on 2026-11-30 with eight rows building beside it;
its mend added three (a busy end flight that waits for a held Linux leg, a red from a failed run
and the gate of the same bytes that flies it again). With neither, the file runs both. The wave case proves
side by side with a barrier, not a clock: each wave-one stand-in ends only once all three have
started. `-EarlySuites` has seven gate runs of its own (T400), its order proved the same way: a stand-in
build ends only once the suite of the preset built before it has started, and in the case of a later
build's failure `msvc-debug`'s suite ends only once `msvc-minimal`'s third attempt has failed. One gives
a suite's settle time as half a second and waits it twice, to hold that the memory check comes after
it. Another completes a verdict the switch wrote (`-Completes`). Every other scenario runs without
the switch, as it stood before it, and two cases over the green batch's run hold the old order: every
build before any suite, the console's markers in sequence and the verdict's fields by name.
`-PipelineCache` has two gate runs and a refusal (T292): every stand-in suite logs what
`ENGINE_TEST_PIPELINE_CACHE` held, absent from the green batch's run, and any other step that has it says
so. The test clears its own copy first: a real gate under the switch hands it to this test too. **The barrier waits on that condition and on no deadline** (T245): until batch 83 it gave
up after 60 s and logged `barrier-timeout`, which failed the wave case once in 55 runs beside a
Linux container build and never alone, so the case had a clock in it after all. Now a gate that
ran wave one a suite at a time would leave its first suite at the barrier for good, the gate
would never end, and CTest's TIMEOUT (3,000 s) ends the part red: slower, never a pass. Its one
other way out is the test run that owns it being gone (`GATE_STANDIN_OWNER`, that run's pid, read
every 50 ms; `barrier-abandoned` in the calls), so a run that is stopped leaves no stand-in
waiting. The detached server leg is waited for to its end the same way, where a 120 s timeout was
the scenarios' other clock. Nothing else in the part waits on time: every order it checks is read
from the stand-ins' calls, which the gate sequences. The unit part's detached-leg case is read the
same way since batch 83's review: its stub leg runs until the case releases it after reading the
launcher's output, where a 15 s bound on that read beside a 20 s sleep could fail a loaded machine
with nothing wrong; a leg that held the pipe keeps the read waiting to its own cap and fails the
case by its mark.

## Known limits

- **A follow-up whose reach exists only where a capability is on** gives the off-configuration
  suites no records, so they read "no verdict" and the gate cannot be green; `-Skip` takes no suite.
  Fail-safe (never a false green): gate such a follow-up with a reach that every configuration has,
  or read the two suites' "no verdict" lines against the reach by hand.
- **No leg has a deadline**: a hung step (a suite, a container, the Linux leg) hangs the gate, which
  then never writes a verdict. Fail-safe (never a false green); a gate that has not ended in twice
  [how long things take](what-to-run.md#how-long-things-take)'s figure is looked at by hand.
- **A test whose own output holds a line that begins `N/M Testing: `** (a tool test printing a CTest
  log) splits its record when the gate reads it: the real record loses its footer and reads as cut
  off. Fail-safe (a false red).
- **The budgets' quiet reading is two looks** (T230): other programs' share of the machine is read
  at a flight's start and end, and 4 to 5 % of the GPU in the desktop's hands reads quiet while it
  puts 0.3 to 0.7 ms on the p99 of the passes that run beside it, which is the whole p99 allowance.
  Batch 75's follow-up gate was red by this alone (2026-11-25: one run over on three p99s, its
  medians on the baseline, and the same tail in the previous batch's binary flown back to back).
  Fail-safe (a false red). The step is still never flown again into a pass: a red budget is read
  against the previous gated binary flown beside the tip, both in the record, and a merge past it
  is the owner's to take. Since 2026-11-25 `frame-budget.ps1 -GpuShare` (off by default, and the
  gate does not pass it) samples the share through a pinned flight and prints it beside the
  verdict; **it decides nothing**, and a red budget stays red whatever it reads
  ([bench](../subsystems/bench.md#frame-budgets), "Other programs' share of the GPU through a
  flight", says what is left before it may: T230 stays open). The gate does not sample it yet
  because the sampling itself is not shown free, and not sized: on 2026-12-05 the desert's total
  p99 read higher sampled in each of three interleaved pairs (+0.049, +0.066, +0.013 ms, mean
  +0.043, past the unsampled flights' spread of 0.035 and inside the sampled ones' 0.089; all three
  one way is one time in eight by chance), while the light run's dearer frame thread in two sampled
  flights is laid by the records to the machine, not to the look
  ([the sampler's cost](../experiments/gpu-share-sampler-cost-2026-12-05.md)). The share is a record
  for a threshold to be set from gates' own flights once a busy day's are on record; until then a
  red stays red, read as before, by hand against the previous gated binary. Under the line of a run
  held to a budget the tool also prints its common rise, the frames on which every pass rose alike,
  read from the flight's own records; a run that failed, lost its device or its session's state, has
  no baseline or was reconstructed gets no such line. It decides nothing either, and bench.md's "A
  common rise, read from the flight's own records" says how to read it.

**What the scripts deliberately do not do**: take or wait on the GPU lock (every test takes it,
ADR-0049); stop a process, theirs included; reset, stack or cherry-pick the gate worktree (the
coordinator's, before the gate); remove a run's pipeline cache (the coordinator's, after the merge);
decide a merge; retry a failed test; read a pass from a console;
write inside the gate worktree other than through the tree's own tools and the `-SamplesFrom` copy;
push without being told to.
