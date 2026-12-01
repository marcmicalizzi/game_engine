#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for the card's watts beside a flight (tools/lib/BoardPower.psm1, roadmap T257). Runs under
  CTest as `tools.board_power`.

.DESCRIPTION
  No GPU and no nvidia-smi: canned sampler lines are reduced over measured windows (inside them only,
  the percentiles, `[N/A]`, a card nvidia-smi does not find, no window at all), and a stand-in for
  nvidia-smi (ENGINE_BOARD_POWER_SMI, a script printing a line every 50 ms until it is stopped) is
  started and stopped: the samples land in the run's folder and the sampler is gone afterwards,
  also when the tool that started it ends without running its `finally`. Then tools/flythrough.ps1
  over a stand-in engine-view puts the watts of its measured window in summary.json and the table,
  and tools/frame-budget.ps1 -FromSummaries reports them as a column held to no limit.

      pwsh tools/board-power.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Import-Module (Join-Path $PSScriptRoot 'lib/BoardPower.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what) }
}

# A sampler line as nvidia-smi writes it (local time), `ms` after a fixed local instant.
$t0 = [datetime]::new(2026, 11, 30, 21, 0, 0, [DateTimeKind]::Local)
$t0ms = ([DateTimeOffset]$t0).ToUnixTimeMilliseconds()
function Line([int]$ms, [string]$w, [string]$u = '97', [string]$m = '12000') {
  '{0}, {1}, {2}, {3}' -f $t0.AddMilliseconds($ms).ToString('yyyy/MM/dd HH:mm:ss.fff', [Globalization.CultureInfo]::InvariantCulture), $w, $u, $m
}
function Window([int]$from, [int]$to, [int]$repeat = 0) {
  [pscustomobject]@{ repeat = $repeat; start_unix_ms = $t0ms + $from; end_unix_ms = $t0ms + $to }
}

Write-Host 'reading the lines'
$read = Read-BoardPowerSamples -Lines @((Line 0 '410.25'), (Line 250 '[N/A]' '[N/A]'), '', 'garbage')
Test-That 'a line is a sample on the wall clock, and [N/A] is no number' {
  $read.Samples.Count -eq 2 -and $read.Samples[0].UnixMs -eq $t0ms -and $read.Samples[0].watts -eq 410.25 -and
  $null -eq $read.Samples[1].watts -and $null -eq $read.Samples[1].util_pct -and $read.Samples[1].memory_mib -eq 12000
}
Test-That 'a line that is not a sample is kept for the reason' { $read.Said -eq 'garbage' }

Write-Host 'the measured frames only'
# The load at 100 W, two repeats' frames at 400..490 W, the warm-up between them at 999 W.
$lines = @((Line 0 '100'), (Line 250 '100'))
for ($i = 0; $i -lt 10; $i++) { $lines += Line (1000 + 250 * $i) ("{0}" -f (400 + 10 * $i)) }
$lines += Line 4000 '999'; $lines += Line 4250 '999'
for ($i = 0; $i -lt 10; $i++) { $lines += Line (5000 + 250 * $i) ("{0}" -f (400 + 10 * $i)) }
$lines += Line 9000 '50'
$samples = (Read-BoardPowerSamples -Lines $lines).Samples
$b = Get-BoardPowerWindow -Samples $samples -Windows @((Window 1000 3250 0), (Window 5000 7250 1))
Test-That 'only the samples inside a window count, both ends included' { $b.count -eq 20 -and -not $b.absent }
Test-That 'the median and the 10th and 90th percentiles are interpolated between ranks' {
  $b.watts.median -eq 445 -and $b.watts.p10 -eq 409 -and $b.watts.p90 -eq 481 -and $b.watts.count -eq 20
}
Test-That 'utilisation and memory are reduced the same way' { $b.util_pct.median -eq 97 -and $b.memory_mib.p90 -eq 12000 }
Test-That 'and the line says watts, range, utilisation and count' { (Format-BoardPower $b) -eq '445 W (409-481), 97 %, n 20' }

# A scratch directory of the test's own, removed at the end.
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-board-power-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $scratch | Out-Null

Write-Host 'absent, with a reason'
$na = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((Line 0 '[N/A]'), (Line 250 '[N/A]'))).Samples -Windows @((Window 0 500))
Test-That 'a board that reads [N/A] for power is absent, its utilisation still read' { $na.absent -match '\[N/A\]' -and $null -eq $na.watts -and $na.util_pct.median -eq 97 }
$nocard = Read-BoardPowerSamples -Lines @('No devices were found')
$nc = Get-BoardPowerWindow -Samples $nocard.Samples -Windows @((Window 0 500)) -Said $nocard.Said
Test-That 'no card: absent, saying what nvidia-smi said' { $nc.absent -eq 'nvidia-smi said: No devices were found' -and $nc.count -eq 0 }
$nw = Get-BoardPowerWindow -Samples $samples -Windows @()
Test-That 'a summary with no measured window: absent, never the whole file' { $nw.absent -match 'no measured window' -and $null -eq $nw.watts }
$out = Get-BoardPowerWindow -Samples $samples -Windows @((Window 20000 21000))
Test-That 'no sample inside the window: absent, saying how many fell outside' { $out.absent -match 'no sample inside' -and $out.absent -match '25 outside' }
$saved = $env:PATH; $savedSmi = $env:ENGINE_BOARD_POWER_SMI
try {
  $env:ENGINE_BOARD_POWER_SMI = ''
  $env:PATH = ''
  $none = Start-BoardPowerSampler -Path (Join-Path $scratch 'never-written.csv')
  Test-That 'no nvidia-smi: nothing started, absent with the reason' { $null -eq $none.Process -and $none.Absent -eq 'no nvidia-smi on this machine' }
  Test-That 'and the summary block says so' { (Get-BoardPower -Sampler $none -Summary $null).absent -eq 'no nvidia-smi on this machine' }
  Stop-BoardPowerSampler $none
} finally { $env:PATH = $saved; $env:ENGINE_BOARD_POWER_SMI = $savedSmi }

$tag = [guid]::NewGuid().ToString('N').Substring(0, 12)
$smi = Join-Path $scratch "smi-stub-$tag.ps1"
@(
  '$i = 0'
  '# Bounded, so a sampler that nothing stops (the job object broken) still ends by itself.'
  'while ($i -lt 1200) {'
  '  $now = (Get-Date).ToString(''yyyy/MM/dd HH:mm:ss.fff'', [Globalization.CultureInfo]::InvariantCulture)'
  '  [Console]::Out.WriteLine("$now, {0}, 88, 2048" -f (300 + ($i % 3)))'
  '  [Console]::Out.Flush(); $i++'
  '  Start-Sleep -Milliseconds 50'
  '}'
) | Set-Content $smi
function Get-Stubs { @(Get-CimInstance Win32_Process -Filter "Name like 'pwsh%'" -ErrorAction SilentlyContinue | Where-Object { "$($_.CommandLine)" -like "*smi-stub-$tag*" }) }
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')

try {
  $env:ENGINE_BOARD_POWER_SMI = $smi
  Write-Host 'a sampler started and stopped'
  $csv = Join-Path $scratch 'run.power.csv'
  $sampler = Start-BoardPowerSampler -Path $csv
  $from = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()
  Start-Sleep -Milliseconds 1500
  $to = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()
  Stop-BoardPowerSampler $sampler
  Test-That 'it started, and is gone once stopped' { $null -ne $sampler.Process -and $sampler.Process.HasExited }
  $block = Get-BoardPower -Sampler $sampler -Summary ([pscustomobject]@{ measured = @([pscustomobject]@{ repeat = 0; start_unix_ms = $from; end_unix_ms = $to }) })
  Test-That 'its lines are in the run''s folder and reduce over the window' { (Test-Path $csv) -and $block.count -ge 5 -and $block.watts.median -ge 300 -and $block.watts.median -le 302 -and $block.util_pct.median -eq 88 }
  Stop-BoardPowerSampler $sampler
  Test-That 'stopping twice is harmless' { $sampler.Process.HasExited }

  if ($IsWin) {
    Write-Host 'a tool that ends without its finally'
    # The child starts a sampler and leaves at once through Environment.Exit, which runs no
    # `finally`: the job object is what takes the sampler with it.
    $child = Join-Path $scratch 'abrupt.ps1'
    @(
      "Import-Module '$(Join-Path $PSScriptRoot 'lib/BoardPower.psm1')' -Force"
      "`$s = Start-BoardPowerSampler -Path '$(Join-Path $scratch 'abrupt.power.csv')'"
      'Start-Sleep -Milliseconds 700'
      '[Environment]::Exit(0)'
    ) | Set-Content $child
    & pwsh -NoProfile -File $child
    Start-Sleep -Milliseconds 500
    Test-That 'the sampler is gone with the tool that started it' { (Test-Path (Join-Path $scratch 'abrupt.power.csv')) -and (Get-Stubs).Count -eq 0 }
  }

  Write-Host 'tools/flythrough.ps1 with the watts'
  # A stand-in engine-view: flies for a second and a half, then prints a summary whose one measured
  # window is its last second.
  $view = Join-Path $scratch 'view-stub.ps1'
  @(
    'Start-Sleep -Milliseconds 1500'
    '$end = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()'
    '$s = [ordered]@{ format = ''engine.flythrough.v1''; views = ''single''; frames = 10; repeats = 1; quiet = $true'
    '  gpu_ms = @{ total = @{ median = 2.0; p95 = 2.1; p99 = 2.2 }; cull = @{ median = 0.1 }; hw = @{ median = 0.5 }; sw = @{ median = 0.0 }; hiz = @{ median = 0.0 }; resolve = @{ median = 1.0 }; rt = @{ median = 0.0 } }'
    '  visible_pairs = @{ median = 10 }; measured = @(@{ repeat = 0; start_unix_ms = $end - 1000; end_unix_ms = $end }) }'
    '$s | ConvertTo-Json -Depth 6 -Compress'
    'exit 0'
  ) | Set-Content $view
  $flyOut = Join-Path $scratch 'fly'
  & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'flythrough.ps1') -Exe $view -Resolutions 640x360 -Occlusion on -WaitQuiet 0 -Out $flyOut *> $null
  $code = $LASTEXITCODE
  $summary = @(Get-Content (Join-Path $flyOut 'summary.json') -Raw | ConvertFrom-Json)[0]
  Test-That 'the run succeeds and its summary carries the watts of its measured frames' {
    $code -eq 0 -and $summary.board_power.count -ge 5 -and $summary.board_power.watts.median -ge 300 -and -not $summary.board_power.absent
  }
  Test-That 'the samples are kept beside the run' { Test-Path (Join-Path $flyOut 'substitute-640x360-occlusion-on.power.csv') }
  Test-That 'the table has the column' { (Get-Content (Join-Path $flyOut 'summary.md') -Raw) -match '\| 30[0-2] W \(30[0-2]-30[0-2]\), 88 %, n \d+ \|' }
  Test-That 'and no sampler outlives the script' { (Get-Stubs).Count -eq 0 }

  Write-Host 'tools/frame-budget.ps1 with the watts'
  # A kept flight re-read: its summary's window and its sampler file, beside the budget file the
  # frame-budget tests write the same way.
  $budget = [pscustomobject]@{
    format = 'engine.frame-budgets.v2'
    machine = [pscustomobject]@{ device = 'Test GPU 9000'; name = 'the test machine'; preset = 'msvc-release' }
    tolerance = [pscustomobject]@{
      gpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 10; ms = 0.05 }; p99 = [pscustomobject]@{ pct = 20; ms = 0.1 } }
      cpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 25; ms = 0.1 }; p99 = [pscustomobject]@{ pct = 50; ms = 0.5 } }
    }
    runs = @([pscustomobject]@{
      id = 'scene-1080p'; scene = 'content/test-scenes/x/scene.json'; path = 'content/test-scenes/x/camera-path.json'
      width = 1920; height = 1080; views = 'single'; repeat = 1; warmup = 30; args = @()
      budgets = [pscustomobject]@{ locked = [pscustomobject]@{
        gpu_ms = [pscustomobject]@{ total = [pscustomobject]@{ median = 2.0; p99 = 4.0 } }
        baseline = [pscustomobject]@{ date = '2026-11-30'; by = 'test'; reason = 'the test''s own' } } }
    })
  }
  $budgetFile = Join-Path $scratch 'budgets.json'
  $budget | ConvertTo-Json -Depth 12 | Set-Content $budgetFile
  $kept = Join-Path $scratch 'kept'
  New-Item -ItemType Directory -Force -Path $kept | Out-Null
  $keptSummary = [pscustomobject]@{
    format = 'engine.flythrough.v1'; device = 'Test GPU 9000'; quiet = $true; identity = 'abc'; frames = 100; repeats = 1
    gpu_ms = [pscustomobject]@{ total = [pscustomobject]@{ median = 2.0; p99 = 4.0 } }
    machine_state = [pscustomobject]@{ start = [pscustomobject]@{ cpu_others_pct = 3.0; gpu_util_pct = 2; session_locked = $true }; end = [pscustomobject]@{ cpu_others_pct = 4.0; gpu_util_pct = 5; session_locked = $true } }
    measured = @((Window 1000 3250 0))
  }
  $keptSummary | ConvertTo-Json -Depth 12 -Compress | Set-Content (Join-Path $kept 'scene-1080p.jsonl')
  $lines | Set-Content (Join-Path $kept 'scene-1080p.power.csv')
  $said = & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $kept -Out (Join-Path $scratch 'kept-report') 2>&1 | Out-String
  $report = Get-Content (Join-Path $scratch 'kept-report/report.md') -Raw
  Test-That 'the verdict is the milliseconds'' alone, and the watts are said beside it' { $LASTEXITCODE -eq 0 -and $said -match 'board power \(recorded, no limit\): 445 W \(409-481\)' }
  Test-That 'the report has the watts as a column held to no limit' { $report -match '\| scene-1080p \| pass \| 445\.0 \| 409\.0 \| 481\.0 \| 97 \| 10 \| \|' }
  Test-That 'and report.json carries the block as numbers' {
    $j = @(Get-Content (Join-Path $scratch 'kept-report/report.json') -Raw | ConvertFrom-Json)[0]
    $j.BoardPower.watts.median -eq 445 -and $j.BoardPower.count -eq 10
  }
  Remove-Item (Join-Path $kept 'scene-1080p.power.csv')
  $null = & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $kept -Out (Join-Path $scratch 'kept-report-2') 2>&1
  Test-That 'a flight with no sampler file is reported absent, and still judged' {
    $LASTEXITCODE -eq 0 -and (Get-Content (Join-Path $scratch 'kept-report-2/report.md') -Raw) -match 'absent: no sampler file beside the run'
  }
} finally {
  $env:ENGINE_BOARD_POWER_SMI = $savedSmi
  Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
