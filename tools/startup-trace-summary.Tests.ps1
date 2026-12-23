#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/startup-trace-summary.ps1 (roadmap T308). Runs under CTest as
  `tools.startup_trace_summary`; no engine binary and no device.

.DESCRIPTION
  Over small traces in the shape `profiling::chrome_trace_json` writes: every time the tool prints
  counts from the `main` milestone, so the same startup launched 4 s slower prints the same text but
  for the line that says how long the launch took; a pair says each launch apart and takes neither
  into a stage; a stage begun after `nearby_stable` is in no column of a pair; a stage only one side
  has is shown; and a trace with no `main` (an older host's) reads from its own origin and says so.

      pwsh tools/startup-trace-summary.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot 'startup-trace-summary.ps1'
$root = Join-Path ([System.IO.Path]::GetTempPath()) ('engine-startup-trace-summary-' + [guid]::NewGuid().ToString('N'))
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$Seen = $null) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false; Write-Host "       threw: $($_.Exception.Message)" }
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    if ($Seen) { @(& $Seen) | ForEach-Object { Write-Host "       saw: $_" } }
  }
}

# A startup whose `main` began $Launch seconds after the launch. Times are seconds from `main`; the
# file's are microseconds from the launch, as the engine writes them.
function New-Trace([string]$name, [double]$Launch, [double]$SceneFile = 2.0, [switch]$NoMain, [string]$Extra = '') {
  $us = { param([double]$s) [math]::Round(($Launch + $s) * 1e6, 3) }
  $stage = { param($n, $s, $d, $tid = 0) [ordered]@{ ph = 'X'; cat = 'startup'; name = $n; pid = 1; tid = $tid; ts = (& $us $s); dur = $d * 1e6
      args = [ordered]@{ id = 1; parent = $null; cpu_ns = [long]($d * 5e8); wait_ns = 0; read_bytes = 1000000; depends = @(); detail = '' } } }
  $mark = { param($n, $s) [ordered]@{ ph = 'i'; s = 'g'; cat = 'milestone'; name = $n; pid = 1; tid = 0; ts = (& $us $s)
      args = [ordered]@{ id = 2; detail = ''; working_set_mib = 90; private_mib = 40; read_mib = 1 } } }
  $events = @(
    [ordered]@{ ph = 'M'; name = 'thread_name'; pid = 1; tid = 0; args = @{ name = 'main' } }
    [ordered]@{ ph = 'M'; name = 'thread_name'; pid = 1; tid = 1; args = @{ name = 'thread 1' } }
    if (-not $NoMain) { & $mark 'main' 0.0 }
    & $stage 'command line' 0.0 0.25
    [ordered]@{ ph = 'C'; name = 'memory MiB'; pid = 1; ts = (& $us 0.3); args = @{ working_set = 1024; private = 512 } }
    & $stage 'device' 0.5 0.75
    & $mark 'device' 1.25
    & $stage 'scene file' 1.5 $SceneFile
    & $stage 'mesh' 1.75 0.5 1
    & $stage 'mesh' 2.5 0.75 1
    if ($Extra) { & $stage $Extra 2.0 1.25 }
    & $mark 'nearby_stable' 5.0
    & $stage 'frame' 6.0 40.0
  )
  $path = Join-Path $root "$name.json"
  [IO.File]::WriteAllText($path, ([ordered]@{ traceEvents = $events; otherData = [ordered]@{ format = 'engine.startup_trace.v1'; dropped = 0 } } | ConvertTo-Json -Depth 6))
  $path
}
function Get-Lines([hashtable]$with) { @((& $tool @with | Out-String -Width 250) -split "`r?`n") }

New-Item -ItemType Directory -Path $root | Out-Null
try {
  $quick = New-Trace quick 1.25
  $slow = New-Trace slow 5.25
  $a = Get-Lines @{ Trace = $quick }
  $b = Get-Lines @{ Trace = $slow }
  $parted = @(for ($i = 0; $i -lt [math]::Max($a.Count, $b.Count); $i++) { if ($a[$i] -cne $b[$i]) { $i } })
  Test-That 'the same startup launched 4 s slower prints the same text but for the launch''s own line' {
    $a.Count -gt 15 -and $parted.Count -eq 1 -and $a[$parted[0]] -match '^before main: 1\.25 s' -and $b[$parted[0]] -match '^before main: 5\.25 s'
  } { $parted | ForEach-Object { "line $($_): '$($a[$_])' against '$($b[$_])'" } }
  Test-That 'the first stage starts at 0, the device at 0.5 s, and a milestone counts from main too' {
    ($a -match '^\s+0\.0\s+0\.\d\s+main\s.*command line').Count -eq 1 -and ($a -match '^\s+1\.5\s+2\.0\s+main\s.*scene file').Count -eq 1 -and
    ($a -match '^\s+0\.0 s\s+main\s').Count -eq 1 -and ($a -match '^\s+5\.0 s\s+nearby_stable').Count -eq 1 -and ($a -match '^last event end: 46\.0 s').Count -eq 1
  } { $a }

  # The pair: the older launch 4 s slower, its scene file a second longer, one stage it alone has.
  $older = New-Trace older 5.25 3.0 -Extra 'json parse'
  $p = Get-Lines @{ Trace = $quick; Against = $older }
  Test-That 'a pair says both launches apart from its rows' { ($p -match '^before main: 1\.25 s, against 5\.25 s').Count -eq 1 } { $p }
  Test-That 'a pair''s milestones count from each trace''s own main' {
    ($p -match '^\s+0\.00\s+0\.00\s+0\.00\s+main$').Count -eq 1 -and ($p -match '^\s+5\.00\s+5\.00\s+0\.00\s+nearby_stable$').Count -eq 1
  } { $p }
  Test-That 'a stage that took a second less says so, and starts at the same time on both sides' {
    ($p -match '^\s+1\.50\s+1\.50\s+2\.00\s+3\.00\s+-1\.00\s+1\s+1\s+scene file$').Count -eq 1
  } { $p }
  Test-That 'stages of one name are summed, and counted' { ($p -match '^\s+1\.75\s+1\.75\s+1\.25\s+1\.25\s+0\.00\s+2\s+2\s+mesh$').Count -eq 1 } { $p }
  Test-That 'a stage one side alone has is shown with no difference' { ($p -match '^\s+-\s+2\.00\s+-\s+1\.25\s+-\s+0\s+1\s+json parse$').Count -eq 1 } { $p }
  Test-That 'a stage begun after nearby_stable is in no column' { ($p -match '\sframe$').Count -eq 0 } { $p }
  $self = Get-Lines @{ Trace = $quick; Against = $slow }
  Test-That 'one startup against itself launched slower differs in no row' { ($self -match '\s[+-]\d+\.\d\d\s').Count -eq 0 -and ($self -match 'scene file$').Count -eq 1 } { $self }

  # A trace with no `main`: its own origin, said; and no pair with one that has it.
  $old = New-Trace nomain 1.25 -NoMain
  $c = Get-Lines @{ Trace = $old }
  Test-That 'a trace with no main reads from its own origin and says so' {
    ($c -match '^no main milestone: every time below counts from the trace''s own origin').Count -eq 1 -and ($c -match '^\s+6\.2 s\s+nearby_stable|^\s+6\.3 s\s+nearby_stable').Count -eq 1
  } { $c }
  Test-That 'a pair with no common zero is refused' {
    $said = ''
    try { [void](Get-Lines @{ Trace = $quick; Against = $old }) } catch { $said = $_.Exception.Message }
    $said -match 'no common zero'
  }
}
finally { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }

if ($failures.Count) {
  Write-Host "startup-trace-summary.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "startup-trace-summary.Tests: all $checks checks passed"
