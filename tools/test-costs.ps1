#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Writes cmake/test-costs.txt, the seconds per test source file a parted test is dealt by, and
  predicts the parts a table deals.

.DESCRIPTION
  tools/test-costs.ps1 -Log <LastTest.log>[,<LastTest.log>...] -Tests <name>[,<name>...]
                       [-Label <name>[,<name>...]] [-BuildDir <build/<preset>> | -CaseFiles <map.json>]
                       [-Holds <holds.jsonl>[,...]] [-Out <cmake/test-costs.txt>]
  tools/test-costs.ps1 -Predict -BuildDir <build/<preset>> [-Table <file>] [-Tests <name>,...]
                       [-Cmake <cmake>]
  tools/test-costs.ps1 -Whole -Log <LastTest.log>[,...] [-Tests <name>,... | -BuildDir <dir>]
                       [-Label <name>,...] [-Holds <holds.jsonl>[,...]] [-Out <cmake/test-costs.txt>]

  Every module and end-to-end test runs with doctest's `--duration=true` (roadmap T77), so a CTest
  log holds one line of seconds a test case, `0.123456 s: <case name>`, under the test that ran it.
  The first form sums them per source file for the named tests (`renderer` covers renderer.1 to
  renderer.10), in each log on its own, and writes one row a file into -Out:

    <test> <basename> <whole seconds>  # <label>

  the seconds of the log that took longest over that file, and that log's label: the slowest
  machine that ran the file is the binding one (docs/ci/what-to-run.md, "Parts dealt by cost"),
  since a part that fits there fits everywhere. A label is -Label's, or the log's name less
  `LastTest-` and `.log` (`LastTest-linux-server.log` is `linux-server`), or for a plain
  `LastTest.log` the build directory it sits in (`build/msvc-debug/Testing/Temporary/`). The rows
  of the named tests are replaced; every other row and the file's leading comment are kept. The
  rows are sorted by test, then seconds (longest first), then name, by ordinal comparison, and the
  seconds are whole, so the same logs write the same bytes on every machine.

  Which file a case is in comes from the test executable itself, `--list-test-cases --no-skip
  --reporters=xml`, found under -BuildDir by the name on the log's `Command:` line — so a log from
  another machine (the GPU server's, fetched with remote-build.ps1 -Fetch) is read against a local
  build of the same commit. -CaseFiles gives the map instead, as JSON
  `{ "<test>": { "<case name>": "<basename>" } }`, which is how the tool's own test runs with no
  build. A case the map does not place is reported and left out, and a case two runs of one log
  both hold (a part rerun after a skip) counts each time. A wait for the GPU lock the test's own
  process printed (`gpu-lock: taken after N s`) is taken off the case it can have been in (below);
  an end-to-end test's children wait out of sight, so its seconds can carry a wait — unless -Holds
  names the run's holds logs (ENGINE_GPU_LOCK_LOG, the gate's `<batch>-<preset>-<tag>-holds.jsonl`):
  then each child's wait (a hold or give-up from `<build>/bin`) inside exactly one end-to-end run's
  window of the same build comes off that run as its own waits do (roadmap T273), and one inside two
  such runs' windows is left in and counted in the summary. -Whole takes -Holds the same way.

  -Predict reads a configured build's parted tests (its CTestTestfile.cmake files: each
  `<test>.<n>` and the files its `--source-file=` filter names; no build needed) and prints, a test a line, each part's seconds
  as -Table (default cmake/test-costs.txt) costs it, first as the build deals the files now and
  then as the configure would deal them by -Table — the configure's own deal
  (engine_deal_test_files, cmake/EngineTestDeal.cmake) run in script mode, never a copy of it. A
  file the table does not name counts 0, and the line says how many there are. It is a prediction
  from one run's seconds, not a measurement. With -Budget <seconds> (the build's
  ENGINE_TEST_WORK_TIMEOUT_S) it also runs the configure's refusal over -Table
  (engine_check_part_budget, roadmap T250): a part past the budget prints `OVER <the sentence the
  configure would stop with>`, naming the count of parts that fits, and the tool exits 3; an
  end-to-end test's parts (the `e2e` label) are said and not held to it, as the configure holds them.

  -Whole writes a whole CTest test's seconds, `<test> * <whole seconds>  # <label>`, which the
  configure deals the GPU chains by (roadmap T89; engine_deal_gpu_chains, cmake/EngineTestDeal.cmake;
  docs/ci/what-to-run.md, "Two GPU chains"): the log's `Test time` less the waits the test's own
  process printed, the slowest log's where several are given. The tests are -Tests by their CTest
  names, or with -BuildDir every test that build labels `gpu` and that is not a part (a part is
  costed by its files). Those tests' `*` rows are replaced and every other row kept.

  tools/test-costs.ps1 -NoDevice -Log <LastTest.log>[,...] [-Tests <name>,...] [-Label <name>,...]

  -NoDevice collects the line the test main prints when a test labelled `gpu` passed and nothing in
  its tree called gfx::Device::create (`engine-test: labelled gpu and opened no device`, roadmap
  T170; docs/ci/what-to-run.md, "Tests that open no device") from a gate's logs, so a label that is
  no longer needed shows up without anyone reading them. It writes nothing; it prints one row a
  test (a part's runs counted under its test, `renderer.1` to `renderer.10` under `renderer`) that
  reported it at least once, with how many of its passing runs did, in which logs, and a verdict:
  `label can come off` when every passing run of every part in every log reported it, `mixed` when
  some did (a part that holds only CPU cases, or a weaker machine whose skips end a case before it
  asks, reports where the test as a whole still opens a device). Only the logs' word is read: a
  test the logs never ran is not in the answer, and a run that failed says nothing. -Tests limits
  it to those tests. Exit 0 whatever it found, 1 a log missing, 2 usage.

  Exit 0 written or predicted, 1 refused, 2 usage, 3 a -Predict -Budget with a part past the budget.
#>
[CmdletBinding()]
param(
  [string[]]$Log,
  [string[]]$Tests,
  [string[]]$Label,
  [string]$BuildDir,
  [string]$CaseFiles,
  [string]$Out,
  [switch]$Predict,
  [switch]$Whole,
  [switch]$NoDevice,
  [string]$Table,
  [string]$Cmake,
  [int]$Budget = 0,
  [string[]]$Holds
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$Tests = @($Tests | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Log = @($Log | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Label = @($Label | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Holds = @($Holds | ForEach-Object { $_ -split ',' } | Where-Object { $_ })

# Ordinal sort of strings, so an order never depends on the machine's culture.
function Sort-Ordinal([string[]]$items) {
  $list = [System.Collections.Generic.List[string]]::new()
  foreach ($i in $items) { $list.Add($i) }
  $list.Sort([StringComparer]::Ordinal)
  return , $list.ToArray()
}

# ---- -Predict ------------------------------------------------------------------------------------

if ($Predict) {
  if (-not $BuildDir) { Write-Host 'usage: tools/test-costs.ps1 -Predict -BuildDir <build/<preset>> [-Table <file>] [-Tests <name>,...] [-Cmake <cmake>]'; exit 2 }
  if (-not (Test-Path -LiteralPath $BuildDir)) { Write-Host "test-costs: no build directory at $BuildDir"; exit 1 }
  if (-not $Table) { $Table = Join-Path $repo 'cmake/test-costs.txt' }
  if (-not (Test-Path -LiteralPath $Table)) { Write-Host "test-costs: no table at $Table"; exit 1 }
  if (-not $Cmake) {
    $found = Get-Command cmake -ErrorAction SilentlyContinue
    if (-not $found) { Write-Host 'test-costs: no cmake on PATH; give -Cmake'; exit 1 }
    $Cmake = $found.Source
  }

  $costs = @{}
  foreach ($line in [IO.File]::ReadAllLines($Table)) {
    $l = ($line -replace '#.*$', '').Trim()
    if ($l -match '^([A-Za-z0-9_.]+)\s+(\S+)\s+(\d+)$') { $costs["$($Matches[1]) $($Matches[2])"] = [int]$Matches[3] }
  }

  # The configure's CTestTestfile.cmake files, read as text rather than through `ctest
  # --show-only`, which leaves out the command of a test whose executable is not built yet: a
  # prediction is wanted right after a configure. A test's name is in brackets as CMake up to 4.3
  # writes it, or quoted as CMake from 4.4 does (roadmap T385), here and under -Whole below.
  $parted = [ordered]@{}
  $e2e = @{}   # parted tests whose parts carry the e2e label: not held to -Budget (T250)
  $testfiles = @(Get-ChildItem -LiteralPath $BuildDir -Recurse -File -Filter 'CTestTestfile.cmake' | Where-Object { $_.FullName -notmatch '[\\/]_deps[\\/]' })
  foreach ($tf in $testfiles) {
    foreach ($line in [IO.File]::ReadLines($tf.FullName)) {
      if ($line -match '^\s*set_tests_properties\(\s*(?:\[=\[|")([A-Za-z0-9_.]+)\.\d+(?:\]=\]|").*\bLABELS\s+"([^"]*)"' -and (($Matches[2] -split ';') -contains 'e2e')) { $e2e[$Matches[1]] = $true }
      if ($line -notmatch '^\s*add_test\(\s*(?:\[=\[|")([A-Za-z0-9_.]+)\.(\d+)(?:\]=\]|")') { continue }
      $base = $Matches[1]; $n = [int]$Matches[2]
      if ($Tests.Count -gt 0 -and $base -notin $Tests) { continue }
      if ($line -notmatch '--source-file=([^"\]]+)') { continue }
      $files = @($Matches[1] -split ',' | Where-Object { $_.StartsWith('*/') } | ForEach-Object { $_.Substring(2) })
      if (-not $parted.Contains($base)) { $parted[$base] = @{} }
      $parted[$base][$n] = $files
    }
  }
  if ($parted.Count -eq 0) { Write-Host "test-costs: $BuildDir has no parted tests$(if ($Tests.Count) { " named $($Tests -join ', ')" })"; exit 1 }

  $scratch = Join-Path ([IO.Path]::GetTempPath()) "engine-test-costs-predict-$([guid]::NewGuid().ToString('N'))"
  New-Item -ItemType Directory -Force -Path $scratch | Out-Null
  $overs = @()
  try {
    foreach ($base in (Sort-Ordinal @($parted.Keys))) {
      $parts = $parted[$base]
      $count = ($parts.Keys | Measure-Object -Maximum).Maximum
      $all = Sort-Ordinal @($parts.Values | ForEach-Object { $_ } | Select-Object -Unique)
      $uncosted = @($all | Where-Object { -not $costs.ContainsKey("$base $_") }).Count
      $now = for ($k = 1; $k -le $count; $k++) {
        $s = 0; foreach ($f in @($parts[$k])) { if ($f -and $costs.ContainsKey("$base $f")) { $s += $costs["$base $f"] } }; $s
      }
      $probe = Join-Path $scratch "$base.cmake"
      $tableArg = ($Table -replace '\\', '/')
      $deal = ($repo -replace '\\', '/') + '/cmake/EngineTestDeal.cmake'
      $script = @(
        "include(`"$deal`")",
        "engine_read_test_costs(`"$tableArg`")",
        "engine_deal_test_files($base $count `"$($all -join ';')`" d)",
        "foreach(k RANGE 0 $($count - 1))",
        '  message(STATUS "part|${k}|${d_load_${k}}")',
        'endforeach()'
      ) -join "`n"
      # -Budget: the configure's own refusal (engine_check_part_budget), over the new table.
      if ($Budget -gt 0 -and -not $e2e.ContainsKey($base)) {
        $script += "`nengine_check_part_budget($base $count `"$($all -join ';')`" $Budget o)`nmessage(STATUS `"over|`${o}`")"
      }
      [IO.File]::WriteAllText($probe, $script, (New-Object System.Text.UTF8Encoding $false))
      $lines = @(& $Cmake -P $probe 2>&1 | ForEach-Object { "$_" })
      if ($LASTEXITCODE -ne 0) { Write-Host "test-costs: the deal failed for ${base}:"; $lines | ForEach-Object { Write-Host "  $_" }; exit 1 }
      $by = @($lines | Where-Object { $_ -match '^-- part\|(\d+)\|(\d+)$' } | ForEach-Object { [int]($_ -split '\|')[2] })
      $fmt = { param($v) ($v | ForEach-Object { '{0,6}' -f $_ }) -join ' ' }
      Write-Host ("{0}: {1} files, {2} not in the table (0 s); parts' seconds now: {3} (largest {4}); by the table: {5} (largest {6})" -f `
          $base, $all.Count, $uncosted, (& $fmt $now), (($now | Measure-Object -Maximum).Maximum), (& $fmt $by), (($by | Measure-Object -Maximum).Maximum))
      $over = @($lines | Where-Object { $_ -match '^-- over\|.' } | ForEach-Object { $_.Substring('-- over|'.Length) })
      if ($over) { $overs += $over[0]; Write-Host "OVER $($over[0])" }
      elseif ($Budget -gt 0 -and $e2e.ContainsKey($base)) { Write-Host "  ${base}: an end-to-end test, its children's waits in its seconds, not held to the budget" }
    }
  } finally {
    Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
  }
  # 3: a part past -Budget, which the configure would refuse (T250).
  if ($overs.Count) { exit 3 }
  exit 0
}

# A log's label: the name less `LastTest-` and `.log`, or a plain LastTest.log's build directory.
function Get-LogLabel([string]$path) {
  $name = [IO.Path]::GetFileNameWithoutExtension($path)
  if ($name -match '^LastTest-(.+)$') { return $Matches[1] }
  $dir = Split-Path -Parent (Resolve-Path -LiteralPath $path).Path
  $parts = @(($dir -replace '\\', '/').Split('/') | Where-Object { $_ })
  if ($parts.Count -ge 3 -and $parts[-1] -eq 'Temporary' -and $parts[-2] -eq 'Testing') { return $parts[-3] }
  return $name
}

# ---- -Holds: the waits an end-to-end test's children made, out of its log's sight (T273) ---------
# An end-to-end test (its executable under `/apps/`) starts engine-view, engine-host and the rest
# from `<build>/bin`, and each child waits for the GPU lock on its own: none of it is printed in the
# test's log, so its `Test time` and its cases carry the machine's line as if it were work (gate b83c:
# engine_view.2 read 1,207 s, 633 s of it work). The gate's holds logs (ENGINE_GPU_LOCK_LOG, one JSON
# line a hold or give-up) say each child's wait, its end and the directory it ran from. A child's
# wait belongs to the end-to-end run of the same build whose window holds the whole wait — from its
# `start time` minute to the end of its `end time` minute, the only resolution CTest writes, read as
# this machine's local time. A wait inside two such runs' windows (two end-to-end tests side by side)
# goes to the one whose app the child is, when that is one run alone (apps/engine_view's tests start
# engine-view.exe), unless the waits it would give that run are more than the run's own seconds;
# otherwise it belongs to neither and is left in, said in the summary rather than guessed.
# Returns "<log index>:<record ordinal>" -> a list of seconds, the ordinal counting every
# `N/M Test:` record of the log, as the readers below do; and Taken, Ambiguous, Seconds.
function Get-ChildWaits([string[]]$logs, [string[]]$holdFiles) {
  $out = [pscustomobject]@{ Waits = @{}; Taken = 0; Ambiguous = 0; Seconds = 0.0; Read = 0; Unreadable = 0 }
  if (-not $holdFiles.Count) { return $out }
  $local = [TimeZoneInfo]::Local
  $events = New-Object System.Collections.Generic.List[object]
  foreach ($h in $holdFiles) {
    if (-not (Test-Path -LiteralPath $h)) { Write-Host "test-costs: no holds log at $h"; exit 1 }
    foreach ($line in [IO.File]::ReadLines($h)) {
      if ($line -notmatch '\S') { continue }
      # A line a process left torn (killed mid-write), or one without its end and wait, is skipped and
      # counted: its wait stays in the rows, which errs long, and the table's refresh still runs.
      $e = try { $line | ConvertFrom-Json -ErrorAction Stop } catch { $null }
      if ($null -eq $e -or $e -isnot [pscustomobject]) { $out.Unreadable++; continue }
      # The directory, without the CTest test's name a hold in a test's tree ends its purpose with (T397).
      if ("$($e.event)" -notin 'hold', 'gave_up' -or "$($e.purpose)" -notmatch '^gpu device: \S+ in (.+?)(?:, test \S+)?$') { continue }
      $dir = ($Matches[1] -replace '\\', '/').TrimEnd('/').ToLowerInvariant()
      $ev = try {
        if (-not ($e.PSObject.Properties['end_unix_ms'] -and $e.PSObject.Properties['waited_ms'] -and [long]$e.end_unix_ms -gt 0)) { throw 'no end or wait' }
        $endUtc = [DateTimeOffset]::FromUnixTimeMilliseconds([long]$e.end_unix_ms).UtcDateTime
        $from = [TimeZoneInfo]::ConvertTimeFromUtc($endUtc.AddMilliseconds(-([double]$e.held_ms + [double]$e.waited_ms)), $local)
        $to = [TimeZoneInfo]::ConvertTimeFromUtc($endUtc, $local)
        [pscustomobject]@{ Dir = $dir; Exe = "$($e.exe)".ToLowerInvariant(); From = $from; To = $to; Wait = [double]$e.waited_ms / 1000.0 }
      } catch { $null }
      if ($null -eq $ev) { $out.Unreadable++; continue }
      $events.Add($ev)
    }
  }
  $out.Read = $events.Count
  if (-not $events.Count) { return $out }
  $year = ($events | ForEach-Object { $_.From.Year } | Measure-Object -Minimum).Minimum
  $inv = [cultureinfo]::InvariantCulture
  $stamp = {
    param($mon, $day, $hm)
    $t = [datetime]::ParseExact("$year $mon $day $hm", 'yyyy MMM dd HH:mm', $inv)
    # A run in December read beside holds in January (or the reverse) is the year next to it.
    if (($t - $events[0].From).TotalDays -gt 180) { $t = $t.AddYears(-1) } elseif (($events[0].From - $t).TotalDays -gt 180) { $t = $t.AddYears(1) }
    $t
  }
  # Every end-to-end run of every log: its build's bin directory and its window.
  $windows = New-Object System.Collections.Generic.List[object]
  for ($i = 0; $i -lt $logs.Count; $i++) {
    $ord = -1; $cur = $null
    foreach ($line in [IO.File]::ReadLines($logs[$i])) {
      if ($line -match '^\d+/\d+ Test: (\S+)$') { $ord++; $cur = [pscustomobject]@{ Key = "${i}:$ord"; Bin = ''; Child = ''; From = $null; To = $null; Seconds = 0.0 }; continue }
      if (-not $cur) { continue }
      if ($line -match '^Test time =\s+(\d+(\.\d+)?) sec') { $cur.Seconds = [double]::Parse($Matches[1], $inv); continue }
      if (-not $cur.Bin -and $line -match '^Command: "([^"]+)"') {
        $exe = $Matches[1] -replace '\\', '/'
        if ($exe -match '^(.*?/build/[^/]+)/apps/([^/]+)/') { $cur.Bin = "$($Matches[1])/bin".ToLowerInvariant(); $cur.Child = "$($Matches[2] -replace '_', '-').exe" }
        continue
      }
      if ($line -match '^"[^"]+" (start|end) time: ([A-Z][a-z]{2}) (\d{2}) (\d{2}:\d{2})') {
        $t = & $stamp $Matches[2] $Matches[3] $Matches[4]
        if ($Matches[1] -eq 'start') { $cur.From = $t } else { $cur.To = $t.AddMinutes(1) }
        if ($cur.Bin -and $cur.From -and $cur.To) { $windows.Add($cur); $cur = $null }
      }
    }
  }
  $byRun = @{}
  foreach ($ev in $events) {
    $in = @($windows | Where-Object { $_.Bin -eq $ev.Dir -and $ev.From -ge $_.From -and $ev.To -lt $_.To })
    # Inside two windows, the child's own name settles it when it is one run's app alone
    # (apps/engine_view's tests start engine-view.exe); otherwise it is left in.
    $named = $false
    if ($in.Count -gt 1) {
      $in = @($in | Where-Object { $_.Child -eq $ev.Exe }); $named = $true
      if ($in.Count -ne 1) { $out.Ambiguous++; continue }
    }
    if ($in.Count -eq 0 -or $ev.Wait -le 0) { continue }
    if (-not $byRun.ContainsKey($in[0].Key)) { $byRun[$in[0].Key] = [pscustomobject]@{ Run = $in[0]; Events = (New-Object System.Collections.Generic.List[object]) } }
    $byRun[$in[0].Key].Events.Add([pscustomobject]@{ Ev = $ev; Named = $named })
  }
  # Children wait side by side (a case starts engine-host and engine-view at once), so a run's waits
  # are the union of their spans, taken off as the stretches it makes, never their sum.
  $stretches = {
    param($kept)
    $spans = @($kept | ForEach-Object { [pscustomobject]@{ From = $_.Ev.From; To = $_.Ev.From.AddSeconds($_.Ev.Wait) } } | Sort-Object From)
    $list = New-Object System.Collections.Generic.List[double]
    $from = $null; $end = $null
    foreach ($sp in $spans) {
      if ($null -ne $end -and $sp.From -le $end) { if ($sp.To -gt $end) { $end = $sp.To }; continue }
      if ($null -ne $end) { $list.Add(($end - $from).TotalSeconds) }
      $from = $sp.From; $end = $sp.To
    }
    if ($null -ne $end) { $list.Add(($end - $from).TotalSeconds) }
    , $list
  }
  # A run cannot have waited longer than it ran: when the union of the waits given to it is past
  # its `Test time`, the name was wrong for some of them (engine_cli's cases start engine-view
  # too), and the waits the name gave it are left in with the other unsettled ones.
  foreach ($k in $byRun.Keys) {
    $b = $byRun[$k]
    $keep = $b.Events.ToArray()
    $parts = & $stretches $keep
    if ($b.Run.Seconds -gt 0 -and ($parts | Measure-Object -Sum).Sum -gt $b.Run.Seconds) {
      $out.Ambiguous += @($keep | Where-Object Named).Count
      $keep = @($keep | Where-Object { -not $_.Named })
      $parts = & $stretches $keep
    }
    if (-not $keep.Count) { continue }
    $out.Waits[$k] = $parts; $out.Taken += $keep.Count; $out.Seconds += ($parts | Measure-Object -Sum).Sum
  }
  $out
}
function Format-ChildWaits($cw) {
  if (-not $Holds.Count) { return '' }
  ("; children's waits from $($Holds.Count) holds log(s): {0} taken off ({1} s), {2} that no window or name settles left in" -f $cw.Taken, ([math]::Round($cw.Seconds, 0).ToString($inv0)), $cw.Ambiguous) +
    $(if ($cw.Unreadable) { "; $($cw.Unreadable) unreadable holds line(s) skipped, their waits left in" } else { '' })
}
$inv0 = [cultureinfo]::InvariantCulture

# ---- -Whole: a whole test's seconds, which the GPU chains are dealt by -----------------------------

if ($Whole) {
  if ($Log.Count -eq 0 -or ($Tests.Count -eq 0 -and -not $BuildDir)) {
    Write-Host 'usage: tools/test-costs.ps1 -Whole -Log <LastTest.log>[,...] [-Tests <name>,... | -BuildDir <dir>] [-Label <name>,...] [-Out <file>]'
    exit 2
  }
  if ($Label.Count -gt 0 -and $Label.Count -ne $Log.Count) { Write-Host "test-costs: $($Label.Count) label(s) for $($Log.Count) log(s)"; exit 2 }
  if (-not $Out) { $Out = Join-Path $repo 'cmake/test-costs.txt' }
  foreach ($l in $Log) { if (-not (Test-Path -LiteralPath $l)) { Write-Host "test-costs: no log at $l"; exit 1 } }
  # Which tests: -Tests by their CTest names, or every test the build labels `gpu` that is not a
  # part (a part is costed by its files, which move between parts; `--source-file=` marks one),
  # read from its CTestTestfile.cmake files as -Predict reads them.
  $names = @($Tests)
  if ($names.Count -eq 0) {
    if (-not (Test-Path -LiteralPath $BuildDir)) { Write-Host "test-costs: no build directory at $BuildDir"; exit 1 }
    $parts = @{}
    $gpu = @{}
    foreach ($tf in @(Get-ChildItem -LiteralPath $BuildDir -Recurse -File -Filter 'CTestTestfile.cmake' | Where-Object { $_.FullName -notmatch '[\\/]_deps[\\/]' })) {
      foreach ($line in [IO.File]::ReadLines($tf.FullName)) {
        if ($line -match '^\s*add_test\(\s*(?:\[=\[|")([^\]"]+)(?:\]=\]|")') {
          $name = $Matches[1]
          if ($line.Contains('--source-file=')) { $parts[$name] = $true }
        }
        if ($line -match '^\s*set_tests_properties\(\s*(?:\[=\[|")([^\]"]+)(?:\]=\]|").*\bLABELS\s+"([^"]*)"') {
          $name = $Matches[1]
          if (($Matches[2] -split ';') -contains 'gpu') { $gpu[$name] = $true }
        }
      }
    }
    $names = Sort-Ordinal @($gpu.Keys | Where-Object { -not $parts.ContainsKey($_) })
    if ($names.Count -eq 0) { Write-Host "test-costs: $BuildDir labels no unparted test gpu"; exit 1 }
  }
  # Per log: each named test's `Test time`, less the waits for the GPU lock its process printed
  # (an end-to-end test's children wait out of sight, so its seconds can carry a wait). A test
  # rerun in one log (after a skip) keeps its longest run.
  # With -Holds, the waits its children made as well (T273).
  $cw = Get-ChildWaits $Log $Holds
  $best = @{}
  for ($i = 0; $i -lt $Log.Count; $i++) {
    $lbl = if ($Label.Count) { $Label[$i] } else { Get-LogLabel $Log[$i] }
    $cur = $null; $wait = 0.0; $ord = -1
    foreach ($line in [IO.File]::ReadLines($Log[$i])) {
      if ($line -match '^\d+/\d+ Test: (\S+)$') {
        $ord++; $cur = if ($Matches[1] -in $names) { $Matches[1] } else { $null }
        $wait = if ($cw.Waits.ContainsKey("${i}:$ord")) { ($cw.Waits["${i}:$ord"] | Measure-Object -Sum).Sum } else { 0.0 }
        continue
      }
      if (-not $cur) { continue }
      if ($line -match 'gpu-lock: taken after (\d+(\.\d+)?) s') { $wait += [double]$Matches[1]; continue }
      if ($line -match '^Test time =\s+(\d+(\.\d+)?) sec') {
        $s = [math]::Max(1, [int][math]::Round([double]$Matches[1] - $wait))
        if (-not $best.ContainsKey($cur) -or $s -gt $best[$cur].Seconds -or
            ($s -eq $best[$cur].Seconds -and [string]::CompareOrdinal($lbl, $best[$cur].Label) -lt 0)) {
          $best[$cur] = [pscustomobject]@{ Seconds = $s; Label = $lbl }
        }
        $cur = $null
      }
    }
  }
  if ($best.Count -eq 0) { Write-Host "test-costs: $($Log -join ', ') ran none of $($names -join ', ')"; exit 1 }
  $header = @(); $keep = @()
  if (Test-Path -LiteralPath $Out) {
    $inHeader = $true
    foreach ($line in [IO.File]::ReadAllLines($Out)) {
      if ($inHeader -and ($line -match '^\s*#' -or $line -match '^\s*$')) { $header += $line; continue }
      $inHeader = $false
      if ($line -match '^\s*([A-Za-z0-9_.]+)\s+\*\s+\d+\s*(#.*)?$' -and $best.ContainsKey($Matches[1])) { continue }
      if ($line -match '\S') { $keep += $line }
    }
  }
  $rows = @((Sort-Ordinal @($best.Keys)) | ForEach-Object { "$_ * $($best[$_].Seconds)  # $($best[$_].Label)" })
  [IO.File]::WriteAllText($Out, (((@($header) + @($keep) + $rows) -join "`n") + "`n"), (New-Object System.Text.UTF8Encoding $false))
  $missing = @($names | Where-Object { -not $best.ContainsKey($_) })
  Write-Host ("test-costs: {0} whole test(s) from {1}; {2} not in any log{3}{4}; wrote {5}" -f $rows.Count, (($Log | ForEach-Object { Split-Path -Leaf $_ }) -join ', '), $missing.Count, $(if ($missing.Count) { " ($($missing -join ', '))" } else { '' }), (Format-ChildWaits $cw), $Out)
  exit 0
}

# ---- -NoDevice: the gpu labels a gate's logs say are no longer needed ------------------------------

if ($NoDevice) {
  if ($Log.Count -eq 0) {
    Write-Host 'usage: tools/test-costs.ps1 -NoDevice -Log <LastTest.log>[,...] [-Tests <name>,...] [-Label <name>,...]'
    exit 2
  }
  if ($Label.Count -gt 0 -and $Label.Count -ne $Log.Count) { Write-Host "test-costs: $($Label.Count) label(s) for $($Log.Count) log(s)"; exit 2 }
  foreach ($l in $Log) { if (-not (Test-Path -LiteralPath $l)) { Write-Host "test-costs: no log at $l"; exit 1 } }
  # Per test (its parts folded in): the passing runs, those that reported no device, and the logs.
  $seen = @{}
  for ($i = 0; $i -lt $Log.Count; $i++) {
    $lbl = if ($Label.Count) { $Label[$i] } else { Get-LogLabel $Log[$i] }
    $cur = $null
    $flush = {
      if ($null -eq $cur -or -not $cur.Passed) { return }
      if (-not $seen.ContainsKey($cur.Test)) { $seen[$cur.Test] = [pscustomobject]@{ Passed = 0; Reported = 0; Logs = (New-Object System.Collections.Generic.List[string]) } }
      $t = $seen[$cur.Test]
      $t.Passed++
      if ($cur.Reported) { $t.Reported++; if (-not $t.Logs.Contains($lbl)) { $t.Logs.Add($lbl) } }
    }
    foreach ($line in [IO.File]::ReadLines($Log[$i])) {
      if ($line -match '^\d+/\d+ Test: (\S+)$') {
        . $flush
        $base = $Matches[1] -replace '\.\d+$', ''
        $cur = if ($Tests.Count -eq 0 -or $base -in $Tests) { [pscustomobject]@{ Test = $base; Reported = $false; Passed = $false } } else { $null }
        continue
      }
      if ($null -eq $cur) { continue }
      if ($line.Contains('engine-test: labelled gpu and opened no device')) { $cur.Reported = $true; continue }
      if ($line -match '^Test Passed\.?\s*$') { $cur.Passed = $true; continue }
    }
    . $flush
  }
  $rows = @((Sort-Ordinal @($seen.Keys)) | Where-Object { $seen[$_].Reported -gt 0 })
  if ($rows.Count -eq 0) {
    Write-Host ("test-costs: no test in {0} reported opening no device" -f (($Log | ForEach-Object { Split-Path -Leaf $_ }) -join ', '))
    exit 0
  }
  foreach ($name in $rows) {
    $t = $seen[$name]
    $verdict = if ($t.Reported -eq $t.Passed) { 'label can come off' } else { 'mixed' }
    Write-Host ("{0}  opened no device in {1} of {2} passing run(s)  [{3}]  {4}" -f $name, $t.Reported, $t.Passed, ((Sort-Ordinal @($t.Logs)) -join ', '), $verdict)
  }
  exit 0
}

# ---- writing the table ---------------------------------------------------------------------------

if ($Log.Count -eq 0 -or $Tests.Count -eq 0) {
  Write-Host 'usage: tools/test-costs.ps1 -Log <LastTest.log>[,...] -Tests <name>[,<name>...] [-Label <name>,...] [-BuildDir <dir> | -CaseFiles <map.json>] [-Out <file>]'
  Write-Host '       tools/test-costs.ps1 -Predict -BuildDir <dir> [-Table <file>] [-Tests <name>,...] [-Cmake <cmake>]'
  exit 2
}
if ($Label.Count -gt 0 -and $Label.Count -ne $Log.Count) { Write-Host "test-costs: $($Label.Count) label(s) for $($Log.Count) log(s)"; exit 2 }
if (-not $Out) { $Out = Join-Path $repo 'cmake/test-costs.txt' }
foreach ($l in $Log) { if (-not (Test-Path -LiteralPath $l)) { Write-Host "test-costs: no log at $l"; exit 1 } }

# One log: per CTest test, the executable it ran and the seconds of each case.
function Read-Log([string]$path, [int]$index) {
  $runs = New-Object System.Collections.Generic.List[object]
  $cur = $null; $ord = -1
  foreach ($line in [IO.File]::ReadLines($path)) {
    if ($line -match '^\d+/\d+ Test: (\S+)$') {
      $name = $Matches[1]
      $base = $name -replace '\.\d+$', ''
      $ord++
      $cur = if ($base -in $Tests) { [pscustomobject]@{ Test = $base; Part = $name; Exe = ''; Cases = [ordered]@{}; Waits = (New-Object System.Collections.Generic.List[double]) } } else { $null }
      if ($cur) {
        # Its children's waits (-Holds, T273) come off its cases as its own printed waits do.
        if ($childWaits.Waits.ContainsKey("${index}:$ord")) { foreach ($w in $childWaits.Waits["${index}:$ord"]) { $cur.Waits.Add($w) } }
        $runs.Add($cur)
      }
      continue
    }
    if (-not $cur) { continue }
    if (-not $cur.Exe -and $line -match '^Command: "([^"]+)"') { $cur.Exe = $Matches[1]; continue }
    if ($line -match 'gpu-lock: taken after (\d+(\.\d+)?) s') { $cur.Waits.Add([double]$Matches[1]); continue }
    if ($line -match '^\s*(\d+\.\d+) s: (.+?)\s*$') {
      $case = $Matches[2]
      $cur.Cases[$case] = [double]$Matches[1] + $(if ($cur.Cases.Contains($case)) { $cur.Cases[$case] } else { 0.0 })
    }
  }
  # A case's duration includes any wait for the GPU lock inside it, which is the machine's and not
  # the case's (2026-11-10: gfx.1's bindless case read 1,726 s, 1,725 of them waiting). The process
  # says how long it waited, but on stderr, which reaches the log ahead of the buffered case lines,
  # so the line order does not say which case waited. Each wait, longest first, comes off the case
  # of the smallest duration that is at least as long as the wait: the only cases it can have been
  # in, and the least time it can misplace. An end-to-end test's children wait out of sight of its
  # log; with -Holds their waits are added to its own (T273), and without it they stay in.
  foreach ($r in $runs) {
    foreach ($w in ($r.Waits | Sort-Object -Descending)) {
      $best = $null
      foreach ($case in @($r.Cases.Keys)) {
        if ($r.Cases[$case] -ge $w -and ($null -eq $best -or $r.Cases[$case] -lt $r.Cases[$best])) { $best = $case }
      }
      if ($null -ne $best) { $r.Cases[$best] = $r.Cases[$best] - $w }
    }
  }
  return , $runs
}

$childWaits = Get-ChildWaits $Log $Holds
$logs = for ($i = 0; $i -lt $Log.Count; $i++) {
  [pscustomobject]@{ Path = $Log[$i]; Label = $(if ($Label.Count) { $Label[$i] } else { Get-LogLabel $Log[$i] }); Runs = (Read-Log $Log[$i] $i) }
}
$allRuns = @($logs | ForEach-Object { $_.Runs } | ForEach-Object { $_ })
if ($allRuns.Count -eq 0) { Write-Host "test-costs: $($Log -join ', ') has none of the tests $($Tests -join ', ')"; exit 1 }
if (@($allRuns | Where-Object { $_.Cases.Count -gt 0 }).Count -eq 0) {
  Write-Host "test-costs: $($Log -join ', ') has the tests but no case durations; was it a run with doctest's --duration=true (every test since T77)?"
  exit 1
}

# Case name to source file, per test.
$map = @{}
if ($CaseFiles) {
  $json = Get-Content -LiteralPath $CaseFiles -Raw | ConvertFrom-Json
  foreach ($t in $json.PSObject.Properties) {
    $m = @{}
    foreach ($c in $t.Value.PSObject.Properties) { $m[$c.Name] = [string]$c.Value }
    $map[$t.Name] = $m
  }
} else {
  if (-not $BuildDir) { Write-Host 'test-costs: give -BuildDir (a build of the same commit) or -CaseFiles'; exit 2 }
  foreach ($t in (Sort-Ordinal @($allRuns | ForEach-Object Test | Select-Object -Unique))) {
    $exeName = [IO.Path]::GetFileNameWithoutExtension((($allRuns | Where-Object Test -eq $t | Select-Object -First 1).Exe -replace '\\', '/').Split('/')[-1])
    $exe = Get-ChildItem -LiteralPath $BuildDir -Recurse -File |
      Where-Object { $_.BaseName -eq $exeName -and ($_.Extension -in @('.exe', '')) -and $_.FullName -notmatch '[\\/]_deps[\\/]' } |
      Select-Object -First 1
    if (-not $exe) { Write-Host "test-costs: no $exeName under $BuildDir"; exit 1 }
    $xml = [xml]((& $exe.FullName --list-test-cases --no-skip --reporters=xml) -join "`n")
    $m = @{}
    foreach ($node in $xml.doctest.TestCase) {
      $file = ($node.filename -replace '\\', '/').Split('/')[-1]
      if ($m.ContainsKey($node.name) -and $m[$node.name] -ne $file) { Write-Host "test-costs: '$($node.name)' is in $($m[$node.name]) and $file; counted against the first" }
      if (-not $m.ContainsKey($node.name)) { $m[$node.name] = $file }
    }
    $map[$t] = $m
  }
}

# Seconds per (test, file) in each log, then the largest over the logs and whose it was.
$best = @{}
$unplaced = 0
$mended = 0
foreach ($lg in $logs) {
  $sums = @{}
  foreach ($r in $lg.Runs) {
    $m = $map[$r.Test]
    foreach ($case in $r.Cases.Keys) {
      $name = $case
      if ($m -and -not $m.ContainsKey($name)) {
        # A log line from another thread can land inside the duration line, cutting the case's
        # name at a `hh:mm:ss.mmm <level>` stamp (gate b58's server log: seven cases). The part
        # before the stamp names the case when exactly one case of the test starts with it.
        $cut = $name -replace '\d{2}:\d{2}:\d{2}\.\d{3}\s+(trace|debug|info|warn|error|fatal)\b.*$', ''
        if ($cut -ne $name -and $cut.Length -gt 0) {
          $hits = @($m.Keys | Where-Object { $_.StartsWith($cut, [StringComparison]::Ordinal) })
          if ($hits.Count -eq 1) { $name = $hits[0]; $script:mended++ }
        }
      }
      if (-not $m -or -not $m.ContainsKey($name)) { $unplaced++; Write-Host "test-costs: $($lg.Label) $($r.Part): '$case' is in no file the map knows; left out"; continue }
      $key = "$($r.Test) $($m[$name])"
      $sums[$key] = $(if ($sums.ContainsKey($key)) { $sums[$key] } else { 0.0 }) + $r.Cases[$case]
    }
  }
  foreach ($key in $sums.Keys) {
    $s = [math]::Max(1, [int][math]::Round($sums[$key]))
    # Ties go to the label that sorts first, so the order of -Log does not change the bytes.
    if (-not $best.ContainsKey($key) -or $s -gt $best[$key].Seconds -or
        ($s -eq $best[$key].Seconds -and [string]::CompareOrdinal($lg.Label, $best[$key].Label) -lt 0)) {
      $best[$key] = [pscustomobject]@{ Seconds = $s; Label = $lg.Label }
    }
  }
}
$runsBy = @($logs | ForEach-Object { $lg = $_; @($lg.Runs | Where-Object { $_.Cases.Count -gt 0 } | Group-Object Test | ForEach-Object { "$($lg.Label) $($_.Name): $($_.Count) run(s)" }) })

# The table: the existing comment block, the other tests' rows, then the named tests' rows by test,
# then cost (longest first), then name. Whole seconds, and never 0 for a file that took any time,
# so a file the table names always counts.
$header = @()
$keep = @()
if (Test-Path -LiteralPath $Out) {
  $inHeader = $true
  foreach ($line in [IO.File]::ReadAllLines($Out)) {
    if ($inHeader -and ($line -match '^\s*#' -or $line -match '^\s*$')) { $header += $line; continue }
    $inHeader = $false
    if ($line -match '^\s*([A-Za-z0-9_.]+)\s+\S+\s+\d+\s*(#.*)?$' -and $Matches[1] -in $Tests) { continue }
    if ($line -match '\S') { $keep += $line }
  }
}
$rows = [System.Collections.Generic.List[object]]::new()
foreach ($key in $best.Keys) {
  $test, $file = $key -split ' ', 2
  $rows.Add([pscustomobject]@{ Test = $test; File = $file; Seconds = $best[$key].Seconds; Label = $best[$key].Label })
}
$rows.Sort([Comparison[object]] {
    param($a, $b)
    $c = [string]::CompareOrdinal($a.Test, $b.Test); if ($c -ne 0) { return $c }
    if ($a.Seconds -ne $b.Seconds) { return $b.Seconds.CompareTo($a.Seconds) }
    return [string]::CompareOrdinal($a.File, $b.File)
  })
$text = @($header) + @($keep) + @($rows | ForEach-Object { "$($_.Test) $($_.File) $($_.Seconds)  # $($_.Label)" })
[IO.File]::WriteAllText($Out, (($text -join "`n") + "`n"), (New-Object System.Text.UTF8Encoding $false))
Write-Host ("test-costs: {0} file(s) for {1} from {2} ({3}); {4} case name(s) cut by a log line and mended; {5} case(s) left out{6}; wrote {7}" -f $rows.Count, ($Tests -join ', '), (($logs | ForEach-Object Label) -join ', '), ($runsBy -join ', '), $mended, $unplaced, (Format-ChildWaits $childWaits), $Out)
exit 0
