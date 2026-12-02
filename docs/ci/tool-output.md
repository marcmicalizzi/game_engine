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
