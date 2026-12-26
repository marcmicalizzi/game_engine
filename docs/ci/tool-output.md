# A tool prints one text on every machine

A tool under `tools/` is run on Windows by people and agents, and under pwsh in the Linux
containers by the gate's tools leg (`tools/linux-build.ps1 -Preset linux-clang-minimal -Test
-Filter '^tools\.'`, [what to run](what-to-run.md)). Its output is matched
by its own `.Tests.ps1` and quoted on pages, so it has to be the same text in both places. This page
says what makes it differ, what the lint holds, and what it leaves to the author (roadmap T261).

## Why the text differs

PowerShell's `-f`, `[string]::Format` and a number's `ToString(<format>)` format by the thread's
culture. Windows runs the user's (`en-*` on this project's machines); pwsh in an Ubuntu container
with no locale runs the **invariant** culture. Most of what the tools print agrees between those
two: the decimal point, the group separator of `N0`, a fixed (`F1`) or custom (`0.###`) number, a
date written with an explicit pattern or `o`/`u`. Two standard numeric formats do not:

| Format | Windows en-* | Invariant (the container) |
|---|---|---|
| `{0:P1}` of 0.556 | `55.6%` | `55.6 %` |
| `{0:C}` of 1 | `$1.00` | the generic currency sign, `¤1.00` |

Batch 81's first gate was red by the first alone: `tools.gpu_pass_metrics` failed 15 of 56 checks
in all three Linux legs and passed on Windows. That tool was mended by pinning the invariant culture
at its top (`[cultureinfo]::CurrentCulture = [cultureinfo]::InvariantCulture`) and writing a share
as `{0:F1}%` of a hundred times the fraction.

## The rule: `culture-format`

`tools/lint.ps1` reads every `.ps1` and `.psm1` under `tools/`, tests included, and reports a `P`
(or `p`) or `C` format: in a composite item (`{0:P1}`, `{1,8:C}`, through `-f` or
`[string]::Format`) or through `ToString('P2')`. A share is written `'{0:F1}%' -f (100 * $f)`.

- **Comments are not read**: a `<# #>` block is blanked with its line breaks kept and a `#` drops
  the rest of its line, so a `#` inside a string hides what follows it on that line: a missed
  report, never a false one.
- **A lower-case `c` is not reported**, because on a `TimeSpan` it is the constant format, which is
  the invariant one; on a number it is the currency format, and nothing in the tree writes that.
- **A string that merely holds `:P` or `:C`** (`'{0}:P'`, a URL's `host:Port`) is not a format item
  and passes.
- **The marker** `# engine-lint: allow-culture-format <reason>` on the line opts it out, and a marker
  with no reason is refused. It has no use in the tree.
- The lint's own two files name the formats to define and test the rule and are not read by it.

`tools/lint.Tests.ps1` holds it: each of a `P` item, a `p` with an alignment, `ToString('P2')`, a
`C` item, `ToString("C0")`, a tool's test and a module under `tools/` is reported with its line; the
formats in comments of both kinds, a share written `F1` and `%`, strings holding `:P` and `:C` and a
TimeSpan's `c` pass; the marker with its reason opts a line out and without one is refused; engine
C++ is not the rule's; and the rule finds nothing in the tree.

## What the rule leaves to the author

What a lint can tell from one line is the two formats whose text differs between the two cultures
the tools actually run under. It cannot tell which tool's output a test matches or a page quotes, so
it does not require a pinned culture. The survey on the day the rule landed (2026-12-01, base
`15617adb1`):

- **The `P` formats**: two besides the one batch 81 mended, `tools/e10-harness.ps1`'s seam share
  and `tools/fetch-foliage.ps1`'s coverage, neither matched by a test. Both now write `{0:F1}%`.
  No `C` format stood.
- **A pinned culture**: one tool of the 26 with a `.Tests.ps1` pins it (`gpu-pass-metrics.ps1`).
- **Fixed, number and custom formats** (`F`, `N`, `0.#`, `#,0`): 95 items in 25 scripts. They print
  the same under en-* and the invariant culture and would differ only under a culture with a
  decimal comma, which no machine or container of the project runs.
- **A date printed with no format**: none found; the tools' dates are written with an explicit
  pattern, `o` or `u`, or are never printed (a start time kept for an elapsed one).

A tool whose output a test matches or a page quotes, and which prints anything beyond those, pins
the invariant culture at its top as `gpu-pass-metrics.ps1` does.

## Two streams have no order between them

PowerShell reads a program's stdout and its stderr through two pipes on two threads, and `2>&1`
(or `*>&1`) hands the lines on in the order they were **read**, not written. Each stream's own lines
keep their order; a line of one can come before, or among, earlier lines of the other. Measured
under pwsh 7.6 on the development machine (2026-12-08, beside other work): of 600 runs of a command
that writes six lines to stderr and then one to stdout, 5 came back with the stdout line out of
place, twice ahead of all six and three times among them.

A line is never broken, so a test that matches **one line** of a merged capture is safe. A test that
matches a message **spanning lines** is not, when the other stream writes anything near it, and
CMake's refusals are that shape: a `FATAL_ERROR`'s text is wrapped over several lines of stderr, and
the configure's last line, `-- Configuring incomplete, errors occurred!`, goes to stdout.
`tools.test_costs` looked for the three wrapped lines of the configure's refusal of a part past its
budget in the merged text, and failed that one check of 62 once (batch 88's join,
`linux-gcc-release`, beside the Windows device tests), on a tree where it had passed in
`linux-clang-debug` minutes before. The failed check printed nothing of what it had met, so the
cause was not read from that run: it is the one this mechanism allows, shown apart from it by the
600 runs (roadmap T326).

What a tool's test does about it:

- **A message that spans lines is read from its own stream**: `2> <file>` beside the pipeline and
  the file read whole (pwsh 7 writes the program's text there as it came, with no error record
  round it), as `test-costs.Tests.ps1`'s configure does.
- **A check on captured output says what it saw when it fails.** That file's `Test-That` takes a
  third block, run only on a failure and printed under the `FAIL` line, because a red in the log of
  a container that is gone cannot be asked again.

No lint holds this: one line cannot say whether a match crosses lines. The survey that day found
five `2>&1` captures of a program's lines in three tests' files, four of them read by line or by
exit code, and one file that collapses whitespace to match across lines (`test-costs.Tests.ps1`: the
mended check, a script-mode error with no stdout line to land in it, and the tool's own single
stream, wrapped by `Out-String`).

## A child that never ran is not a wrong answer

Most tools tests start their tool in a pwsh of its own and read its exit code and its text. A pwsh
that dies before it reads the script leaves an exit code and a text too, and the check then failed as
if the tool had answered wrongly: `tools.slot`'s "claim without -Owner is a usage error (2)" did so
once, on a path that can only exit 2 (roadmap T297). So a tools test starts its child through
[`tools/lib/TestChild.psm1`](../../tools/lib/TestChild.psm1), which gives a verdict beside the code:

| Verdict | What happened |
|---|---|
| `answered` | the script was reached and the process exited; the code is the script's, or a kill's if something ended it part-way |
| `never-ran` | the host could not be started, or it exited before the script's first statement; a script that is not there is this too, since nothing the test asked for ran |
| `killed` | it outlived the helper's timeout (900 s, under CTest's 1500; `-TimeoutSeconds`) and was stopped with every process under it |

**A mark tells the first two apart.** The child runs `tools/lib/TestChildStart.ps1`, which writes a
file and then becomes the script. A mark that cannot be written (a temp folder that is full or not
there) stops the child before the script, exit 73, and the failure says so: no file, no script. An exit code cannot do it: a runtime that found
no memory to start in exited 137, a kill's code as well, and an empty output is what many scripts that
ran leave. The mark is a file and not a line, so the child's output is its script's own. A `-Command`
text that does not parse is `never-ran`: its mark is written by the same text, and none of it ran.

**A child that never ran, or was killed, fails the next check whatever that check asked**, because "the
exit code is not 0" holds of a child that never ran; a file's last check, `no child was lost after the
last check above`, asks nothing else, for a child started after the others. It is not started again. One that answered and left a process holding its output
until the timeout is a fault as well (`the child left a process running`): the process is not stopped, since
its parent is gone and with it the way to find it. What a failure prints:

```
  FAIL claim without -Owner is a usage error (2)
       the child never ran (exit 137 after 0.1 s): pwsh -NoProfile -File <repo>/tools/slot.ps1 claim -Slot 1 -SlotsDir <scratch>/slots
         why: the host exited before the script's first statement
         it said: GC heap initialization failed with error 0x8007000E
         it said: Failed to create CoreCLR, HRESULT: 0x8007000E
         started 2026-12-23 21:16:48.893; not tried again
         the machine then: load average 7.06 7.46 6.75 on 4 processors; memory 14181 of 16087 MB available, swap 0 of 0 MB free; 103 processes; temp folder 32587 MB free
```

(a pwsh given too little address space on purpose). The same is said in one line when the child ends,
for a test that stops on an error of its own before its next check. A check that fails on a child that
did answer prints `last child: answered, exit <n> after <s>` and its text.

In a test: `Invoke-TestScript <script> <arguments>` for `& pwsh -NoProfile -File <script> <arguments>`
(it sets `$LASTEXITCODE` as that does; the result has `Code`, `Out`, `Lines`, `Err`),
`Invoke-TestChild` for a host, host switches, a timeout or a `-Command` text, `Start-TestChild` for a
child beside the test, and in the test's own check function `Confirm-TestChild` on the result and
`Get-TestChildReport` where it prints `FAIL`. Two things differ from `& pwsh`: `-Switch:$false` is
refused, since a value bound by a colon does not survive the second binding, and an error PowerShell
raises about the call itself (a parameter the script does not have) is printed with the place it was
called from, over several lines. On Windows such an error is expected to be broken at the console's width as
well, wherever that width is above zero, because it now has a place in a script; the first Windows run, the
whole `msvc-debug` suite on 2026-12-25, had no check fail on it: a check that matches such a message across
words may need the text with its line ends taken out, and its colour codes before them, which PowerShell
writes to a pipe too, at each end of a wrapped line (`tools.package_notices` failed on that in a Linux
container, 2026-12-26). `tools.test_child` holds all of this, and that every other tools test
(21 files start one), in the forms the guard holds, starts its pwsh this way or says why not on the line
or the one above it (`# test-child: direct, <reason>`: five, four whose subject is the process itself and
a stand-in's own text).

The guard reads the text a line at a time, so it knows a start by its spelling:

- **Held**: `& pwsh`; `& $pwsh`, or any variable whose name begins with `pwsh`; `&` with the process's own
  path (`[Environment]::ProcessPath` or `(Get-Process -Id $PID).Path`); `Start-Process`, at once or after
  `-FilePath`, with one of those or `$held`; `[…ProcessStartInfo]::new(` with such a variable or the
  process's own path first.
- **Not held**: a bare `pwsh` with no `&`; a quoted name (`& 'pwsh'`); `& pwsh.exe`; a variable of another
  name (`$held` too, after `&`); `Start-Process` with another parameter first; `ProcessStartInfo` with a
  quoted name or made another way; a process start call by name (`[Process]::Start('pwsh', …)`);
  `Start-Job`; and `& pwsh` or `& $pwsh` with nothing after it on its line.

A test that needs one of the second list goes through the module all the same. A form joins the pattern
together with a case of its own in `tools/test-child.Tests.ps1`.

**Load alone has not brought one about** (2026-12-23, pwsh 7.4.12 on Linux, 4 processors, 16 GB with 13 GB
or more free in the readings kept). 2,360 starts of `slot.ps1 claim` with no `-Owner` all exited 2 with
their mark: 360 of them 30 and 40 at a time with an empty home folder shared by each batch, as in a fresh
container, and 2,000 twelve at a time. Beside the 2,000 and after them 17 tools tests were set to run twenty times
each, eight at a time. No check of theirs said that a child never ran, and 5,966 marks were counted; that
is a count of the children that arrived, so it cannot show one that did not. `tools.gpu_pass_metrics`
timed out there at CTest's 1,500 s with 65 of its 146 checks passed and none failed, beside the extra
starts, and what its child was doing at the end is not known; run by itself afterwards, four at a time, it
passed 20 of 20. The one-minute load average was 20 to 60 for most of it and 104 at the highest reading
kept; none was kept for the 360. What all this does not cover is a machine short of memory or of
processes, which is where a start is known to fail: 300 MB of address space gives the lines quoted above.
