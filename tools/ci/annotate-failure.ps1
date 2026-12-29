#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Says in a hosted job's public annotations what failed in it (docs/ci/hosted-ci.md).

.DESCRIPTION
  A job's log needs a sign-in to read; its annotations do not. Without this a red job says
  "Process completed with exit code 1" to anyone who is not signed in, and to every tool here.

      pwsh tools/ci/annotate-failure.ps1 -Kind facts                    # the machine: a notice
      pwsh tools/ci/annotate-failure.ps1 -Kind build -Log <ninja log>   # each failed step and its error
      pwsh tools/ci/annotate-failure.ps1 -Kind test  -Log <ctest log>   # each failed test, why, its seconds

  It reads a log and prints workflow commands. It decides nothing: the step that failed has already
  failed the job, and this one always exits 0, its own fault included (a warning says so), so that it
  can turn no job red. The runner keeps ten errors a step and cuts a message at 4,096 characters, so
  the first annotation names every failure that fits and the next -Max carry the text of one each.

  It quotes the log's own lines, which anyone signed in can read, and three of the image's variables
  by name (ImageOS, ImageVersion, WindowsSDKVersion): no other variable's value.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][ValidateSet('facts', 'build', 'test')][string]$Kind,
  [string]$Log = '',
  [string]$Job = '',
  [ValidateRange(1, 9)][int]$Max = 8
)

$ErrorActionPreference = 'Stop'
# Under the runner's 4,096, with room for the mark that says a message was cut.
$messageLimit = 4000

# GitHub's escapes for a workflow command: the message's, and the two more a property needs.
function Format-Message([string]$text) { $text.Replace('%', '%25').Replace("`r", '').Replace("`n", '%0A') }
function Format-Property([string]$text) { (Format-Message $text).Replace(':', '%3A').Replace(',', '%2C') }
# A name keeps its end, which is the file; a line of output keeps its start.
function Limit-Name([string]$name) { if ($name.Length -gt 160) { '...' + $name.Substring($name.Length - 157) } else { $name } }
function Limit-Line([string]$line) {
  # A colour sequence or another control character would reach the page as noise.
  $line = ($line -replace '\x1b\[[0-9;]*[A-Za-z]', '') -replace '[\x00-\x08\x0b\x0c\x0e-\x1f]', ''
  if ($line.Length -gt 400) { $line.Substring(0, 400) + ' ...' } else { $line }
}
function Write-Annotation([string]$level, [string]$title, [string[]]$lines) {
  $message = @(foreach ($line in $lines) { Limit-Line $line }) -join "`n"
  if ($message.Length -gt $messageLimit) { $message = $message.Substring(0, $messageLimit) + ' ...' }
  Write-Output ('::{0} title={1}::{2}' -f $level, (Format-Property $title), (Format-Message $message))
}

# The machine as one line a fact. Free disk and memory are read again after a failure, because a
# runner that ran out of either fails in whatever step came next. A fact that cannot be read is left
# out and costs the others nothing.
function Get-Facts {
  $readers = @(
    { if ($env:ImageOS) { 'image {0} {1}' -f $env:ImageOS, $env:ImageVersion } }
    { '{0} processors' -f [Environment]::ProcessorCount }
    {
      $cl = Get-Command cl -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
      if ($cl) { 'cl {0}' -f $cl.Version }
    }
    { if ($env:WindowsSDKVersion) { 'Windows SDK {0}' -f $env:WindowsSDKVersion.TrimEnd('\') } }
    {
      if (-not $IsWindows) {
        foreach ($compiler in 'clang++', 'g++') {
          if (Get-Command $compiler -CommandType Application -ErrorAction SilentlyContinue) { @(& $compiler --version)[0] }
        }
      }
    }
    {
      $drive = (Get-Location).Drive
      if ($drive) { '{0:F1} GB free where the tree is built' -f ($drive.Free / 1e9) }
    }
    {
      if ($IsWindows) {
        $os = Get-CimInstance Win32_OperatingSystem
        '{0:F1} GB of memory, {1:F1} GB of commit free of {2:F1}' -f ($os.TotalVisibleMemorySize / 1e6), ($os.FreeVirtualMemory / 1e6), ($os.TotalVirtualMemorySize / 1e6)
      } elseif (Test-Path -LiteralPath /proc/meminfo) {
        (Get-Content -LiteralPath /proc/meminfo -TotalCount 3) -replace '\s+', ' ' -join ', '
      }
    }
  )
  foreach ($reader in $readers) { try { & $reader } catch { Write-Verbose "a fact could not be read: $_" } }
}

# Ninja prints `FAILED: [code=2] <output>...` (`FAILED: <output>` from an older one), the command on
# the next line, the command's output, then the next step's `[n/m] ...`.
function Read-BuildFailures([string[]]$text) {
  # `warning C4702` too: under /WX cl says only C2220, "the following warning is treated as an error",
  # and the warning after it is the cause. An error's number has no letters in slangc's.
  $telling = '\berror(?: [A-Z]*\d+\b|\[\w+\]| ?:)|\bwarning [A-Z]+\d+\b|\bundefined reference\b|\bout of memory\b|\bCMake Error\b|\bKilled\b'
  for ($i = 0; $i -lt $text.Length; $i++) {
    if ($text[$i] -notmatch '^FAILED: (?:\[code=(-?\d+)\] )?(\S+)') { continue }
    $why = if ($Matches[1]) { "exit $($Matches[1])" } else { 'failed' }
    $name = $Matches[2]
    $output = [System.Collections.Generic.List[string]]::new()
    for ($j = $i + 2; $j -lt $text.Length -and $text[$j] -notmatch '^(\[\d+/\d+\] |FAILED: |ninja: )'; $j++) {
      if ($text[$j].Trim()) { $output.Add($text[$j].TrimEnd()) }
    }
    $lines = @($output | Where-Object { $_ -match $telling } | Select-Object -Unique -First 6)
    # A tool that died with no error line of its own: its first words and its last.
    if (-not $lines) { $lines = @(@($output | Select-Object -First 2) + @($output | Select-Object -Last 2) | Select-Object -Unique) }
    [pscustomobject]@{ Name = $name; Why = $why; Lines = $lines }
  }
}

# CTest's summary names every failure with its reason; the progress line has the seconds and, with
# the presets' outputOnFailure, the test's output runs from it to the next progress line. A Windows
# crash breaks both lines, because CTest's reason for one ends in a line break of its own:
# `***Exit code 0xc0000409`, then the seconds on a line alone, and `(Exit code 0xc0000409` with the
# bracket on the next.
function Read-TestFailures([string[]]$text) {
  $telling = 'ERROR: \w+Sanitizer|SUMMARY: \w+Sanitizer|runtime error:|ERROR: (CHECK|REQUIRE|test case)|FATAL ERROR:|^values: |\[engine\] assertion failed|^FAIL\b|^CMake Error'
  $boundary = '^\s*(\d+/\d+ Test\s+#\d+:|Start\s+\d+:)'
  $summary = -1
  for ($i = $text.Length - 1; $i -ge 0; $i--) { if ($text[$i] -like 'The following tests FAILED:*') { $summary = $i; break } }
  if ($summary -lt 0) { return }
  # By number and name: a failed test of the tools prints progress lines of its own fixtures.
  $progress = @{}
  for ($i = 0; $i -lt $summary; $i++) {
    if ($text[$i] -notmatch '^\s*\d+/\d+ Test\s+#(\d+): (\S+) (.*)$') { continue }
    $key = '{0} {1}' -f $Matches[1], $Matches[2]
    $rest = $Matches[3]; $from = $i + 1; $seconds = ''
    if ($rest -match '([\d.]+) sec\s*$') { $seconds = $Matches[1] }
    elseif ($text[$i + 1] -match '^\s*([\d.]+) sec\s*$') { $seconds = $Matches[1]; $from = $i + 2 }
    $progress[$key] = @{ From = $from; Seconds = $seconds }
  }
  for ($i = $summary + 1; $i -lt $text.Length; $i++) {
    if ($text[$i] -notmatch '^\s*(\d+) - (\S+) \(([^)]*)') { continue }
    $name = $Matches[2]; $why = $Matches[3].Trim()
    $run = $progress['{0} {1}' -f $Matches[1], $Matches[2]]
    $lines = [System.Collections.Generic.List[string]]::new()
    if ($run) {
      if ($run.Seconds) { $why = '{0} after {1} s' -f $why, $run.Seconds }
      # doctest heads a passing case that printed a message the same way as a failing one, so a
      # case's name is kept only when an error follows it.
      $case = ''
      $last = [System.Collections.Generic.Queue[string]]::new()
      # A test's own death is the last fault it prints, its case's line and the fault's; one that
      # starts children that die quotes theirs before it. The last two are kept apart from the eight
      # lines, so that they neither push out the check that failed nor are pushed out by the rest.
      $faults = [System.Collections.Generic.Queue[string]]::new()
      for ($j = $run.From; $j -lt $summary -and $text[$j] -notmatch $boundary; $j++) {
        $line = $text[$j].Trim()
        if (-not $line) { continue }
        $last.Enqueue($line)
        if ($last.Count -gt 3) { $null = $last.Dequeue() }
        if ($line -like 'TEST CASE:*') { $case = $line; continue }
        # A fault names its own case, or came outside every one: never under the last case's name.
        if ($line -cmatch '^engine: fatal: |^engine-test: the case that was running: ') {
          if (-not $faults.Contains($line)) { $faults.Enqueue($line) }
          if ($faults.Count -gt 2) { $null = $faults.Dequeue() }
          continue
        }
        if ($lines.Count -ge 8 -or $line -notmatch $telling -or $lines.Contains($line)) { continue }
        if ($case) { $lines.Add($case); $case = '' }
        $lines.Add($line)
      }
      $lines.InsertRange(0, $faults.ToArray())
      # Nothing telling, as in most timeouts: its last words, which say how far it got.
      if ($lines.Count -eq 0) { foreach ($line in $last) { $lines.Add($line) } }
    }
    [pscustomobject]@{ Name = $name; Why = $why; Lines = @($lines) }
  }
}

try {
  if ($Kind -eq 'facts') {
    Write-Annotation 'notice' "$Job runner" @(Get-Facts)
    exit 0
  }
  if (-not $Log -or -not (Test-Path -LiteralPath $Log)) {
    Write-Annotation 'warning' "$Job $Kind" @('no log to read: the step ended before it wrote one')
    exit 0
  }
  $text = [System.IO.File]::ReadAllLines((Resolve-Path -LiteralPath $Log).ProviderPath)
  # Each failure: Name, Why (one short word or phrase) and Lines (its own output, the telling lines).
  $found = @(if ($Kind -eq 'build') { Read-BuildFailures $text } else { Read-TestFailures $text })
  $facts = @(Get-Facts)

  if ($found.Count -eq 0) {
    $tail = @($text | Where-Object { $_.Trim() } | Select-Object -Last 5)
    Write-Annotation 'error' "$Job $Kind" (@('failed, and its log names no step or test; its last lines:') + $tail + $facts)
    exit 0
  }
  # The names that fit, then the machine: the facts' room is set aside, so names never push them out.
  $room = $messageLimit - 40 - ($facts -join "`n").Length
  $shown = [System.Collections.Generic.List[string]]::new()
  foreach ($failure in $found) {
    $name = '{0} ({1})' -f (Limit-Name $failure.Name), $failure.Why
    $room -= $name.Length + 1
    if ($room -lt 0) { $shown.Add(('... and {0} more' -f ($found.Count - $shown.Count))); break }
    $shown.Add($name)
  }
  Write-Annotation 'error' ('{0} {1}: {2} failed' -f $Job, $Kind, $found.Count) (@($shown) + $facts)
  foreach ($failure in ($found | Select-Object -First $Max)) {
    Write-Annotation 'error' ('{0}: {1}' -f $Job, (Limit-Name $failure.Name)) (@($failure.Why) + @($failure.Lines))
  }
} catch {
  Write-Annotation 'warning' "$Job $Kind" @("tools/ci/annotate-failure.ps1 could not read this: $($_.Exception.Message)")
}
exit 0
