#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for the frame-budget gate's rules (tools/lib/FrameBudget.psm1, tools/frame-budget.ps1).
  Runs under CTest as `tools.frame_budget`.

.DESCRIPTION
  The gate decides whether a change merges (ADR-0018), so its arithmetic and its verdicts are held
  as rules over summaries written here, with no GPU: a number within its tolerance passes and one
  past it fails naming the pass; an over on a busy machine is inconclusive and a pass on one is a
  pass; another adapter's run is skipped; a summary missing a budgeted pass fails; a re-baseline
  records who and why and refuses no reason. The Windows session's state is injected into the
  summaries (New-Summary -session): a flight is held only to its own state's budget, a state the run
  holds no budget for is compared with nothing (exit 6), and a re-baseline writes its own state's
  set beside the other (T161). Then the committed budget file is read, so a malformed
  edit to it fails here before it fails a merge, and the script compares a summary directory
  without flying anything (-FromSummaries).

      pwsh tools/frame-budget.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

# A session's budget set: the total and the cull, the frame thread, and who set it.
function New-Set([double]$total = 2.0, [double]$cull = 0.3, [string]$date = '2026-10-07') {
  [pscustomobject]@{
    gpu_ms = [pscustomobject]@{
      total = [pscustomobject]@{ median = $total; p99 = 2.0 * $total }
      cull = [pscustomobject]@{ median = $cull; p99 = 0.4 }
    }
    cpu_ms = [pscustomobject]@{ median = 0.5; p99 = 1.0 }
    baseline = [pscustomobject]@{ date = $date; by = 'test'; reason = 'the test''s own' }
  }
}
# One run holding a locked budget only, as the committed file did when T161 landed.
function New-Budget {
  [pscustomobject]@{
    format = 'engine.frame-budgets.v2'
    machine = [pscustomobject]@{ device = 'Test GPU 9000'; name = 'the test machine'; preset = 'msvc-release' }
    tolerance = [pscustomobject]@{
      gpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 10; ms = 0.05 }; p99 = [pscustomobject]@{ pct = 20; ms = 0.1 } }
      cpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 25; ms = 0.1 }; p99 = [pscustomobject]@{ pct = 50; ms = 0.5 } }
    }
    runs = @([pscustomobject]@{
      id = 'scene-1080p'; scene = 'content/test-scenes/x/scene.json'; path = 'content/test-scenes/x/camera-path.json'
      width = 1920; height = 1080; views = 'single'; repeat = 1; warmup = 30; args = @('--shadows', 'csm')
      budgets = [pscustomobject]@{ locked = (New-Set) }
    })
  }
}
# A summary as engine-view writes it. -session injects the Windows session's state at the two ends
# of the flight ('locked', 'unlocked', 'changed' for locked then unlocked, 'unknown' for nulls):
# the harness reads it from the machine (LogonUI.exe), so this is the only way a test reaches a
# state the machine running it is not in.
function New-Summary([double]$total = 2.0, [double]$totalP99 = 4.0, [double]$cull = 0.3, [bool]$quiet = $true,
                     [string]$device = 'Test GPU 9000', [double]$cpu = 0.5, [string]$session = 'locked') {
  $ends = switch ($session) { 'locked' { @($true, $true) } 'unlocked' { @($false, $false) } 'changed' { @($true, $false) } default { @($null, $null) } }
  [pscustomobject]@{
    format = 'engine.flythrough.v1'; device = $device; quiet = $quiet; identity = 'abc'; frames = 100; repeats = 1
    gpu_ms = [pscustomobject]@{
      total = [pscustomobject]@{ median = $total; p99 = $totalP99 }
      cull = [pscustomobject]@{ median = $cull; p99 = 0.4 }
      hw = [pscustomobject]@{ median = 0.05; p99 = 0.07 }
      sw = [pscustomobject]@{ median = 0.0; p99 = 0.0 }
    }
    cpu_ms = [pscustomobject]@{ median = $cpu; p99 = 1.0 }
    machine_state = [pscustomobject]@{
      start = [pscustomobject]@{ cpu_others_pct = 3.0; gpu_util_pct = 2; session_locked = $ends[0] }
      end = [pscustomobject]@{ cpu_others_pct = 4.0; gpu_util_pct = 5; session_locked = $ends[1] }
    }
  }
}
function Row($result, [string]$line, [string]$stat) { $result.Rows | Where-Object { $_.Line -eq $line -and $_.Stat -eq $stat } | Select-Object -First 1 }

Write-Host 'the limit'
Test-That 'is the budget plus its percentage plus its milliseconds' { [math]::Abs((Get-FrameBudgetLimit 2.0 10 0.05) - 2.25) -lt 1e-12 }
Test-That 'a tiny pass is held by the milliseconds, not the percentage' { [math]::Abs((Get-FrameBudgetLimit 0.01 10 0.05) - 0.061) -lt 1e-12 }

Write-Host 'a run against its budget'
$b = New-Budget
$run = $b.runs[0]
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary)
Test-That 'at its budget it passes, with a row per budgeted number' { $r.Verdict -eq 'pass' -and $r.Rows.Count -eq 6 }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -total 2.24)
Test-That 'inside the tolerance it passes' { $r.Verdict -eq 'pass' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -total 2.26)
Test-That 'past it on a quiet machine it is over, and the row says which pass and statistic' {
  $r.Verdict -eq 'over' -and (Row $r 'gpu_ms.total' 'median').Over -and -not (Row $r 'gpu_ms.total' 'p99').Over
}
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -totalP99 4.95)
Test-That 'a p99 past its own looser tolerance is over' { $r.Verdict -eq 'over' -and (Row $r 'gpu_ms.total' 'p99').Over }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -totalP99 4.85)
Test-That 'a p99 inside it is not' { $r.Verdict -eq 'pass' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -cull 0.5)
Test-That 'a pass other than the total goes over by itself' { $r.Verdict -eq 'over' -and (Row $r 'gpu_ms.cull' 'median').Over }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -cpu 0.8)
Test-That 'the frame thread''s cpu_ms has its own tolerance' { $r.Verdict -eq 'over' -and (Row $r 'cpu_ms' 'median').Over }

Write-Host "other programs' share of the GPU through a flight (T230): sampled on request, deciding nothing"
# The counters' instances as the WMI class names them. The flight (4242) has its device on adapter
# c3a1; another adapter's engines and a video decode engine do not count; the others on the 3D,
# compute and copy engines of c3a1 are summed per engine and the busiest is the share.
$looks = @(
  @{ Path = 'pid_4242_luid_0x00000000_0x0000c3a1_phys_0_eng_0_engtype_3D'; CookedValue = 90.0 },
  @{ Path = 'pid_100_luid_0x00000000_0x0000c3a1_phys_0_eng_0_engtype_3D'; CookedValue = 3.0 },
  @{ Path = 'pid_200_luid_0x00000000_0x0000c3a1_phys_0_eng_0_engtype_3D'; CookedValue = 1.5 },
  @{ Path = 'pid_300_luid_0x00000000_0x0000c3a1_phys_0_eng_2_engtype_Copy'; CookedValue = 4.0 },
  @{ Path = 'pid_100_luid_0x00000000_0x0000c3a1_phys_0_eng_3_engtype_VideoDecode'; CookedValue = 30.0 },
  @{ Path = 'pid_500_luid_0x00000000_0x0000ffff_phys_0_eng_0_engtype_3D'; CookedValue = 50.0 }
) | ForEach-Object { [pscustomobject]$_ }
Test-That 'a look sums the others on each 3D, compute and copy engine of the flight''s adapter and takes the busiest' {
  [math]::Abs((ConvertFrom-GpuEngineSamples -Samples $looks -ExcludePid 4242) - 4.5) -lt 1e-9
}
Test-That 'a video decode engine and another adapter''s engines never count' {
  (ConvertFrom-GpuEngineSamples -Samples @($looks[0], $looks[4], $looks[5]) -ExcludePid 4242) -eq 0
}
Test-That 'no engine instance, or a flight with none yet (its adapter unknown), is no reading' {
  $null -eq (ConvertFrom-GpuEngineSamples -Samples @([pscustomobject]@{ Path = 'processor(_total)'; CookedValue = 9 })) -and
    $null -eq (ConvertFrom-GpuEngineSamples -Samples @($looks[1], $looks[2]) -ExcludePid 4242)
}
# Batch 75's figures: 4 to 5 % in the desktop's hands while three p99 lines went over.
$desktop = Get-GpuShareSummary -Samples @(4.2, 4.8, 4.5, 5.0, 4.4)
Test-That 'the share is summarized against the provisional threshold and decides nothing' {
  $desktop.PastThreshold -and $desktop.Provisional -and -not $desktop.Decides -and $desktop.Count -eq 5 -and $desktop.ThresholdPct -eq 2.0
}
$medianOver = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -total 2.26) -GpuShare $desktop
$p99Over = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -totalP99 4.95) -GpuShare $desktop
$cpuOver = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -cpu 0.8) -GpuShare $desktop
$passShare = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary) -GpuShare $desktop
Test-That 'with a share past the threshold an over on a median, a p99 or cpu_ms stays over, and a pass stays a pass' {
  $medianOver.Verdict -eq 'over' -and $p99Over.Verdict -eq 'over' -and $cpuOver.Verdict -eq 'over' -and $passShare.Verdict -eq 'pass' -and
    (Get-FrameBudgetExitCode -Results @($p99Over)) -eq 1
}
Test-That 'the share is said beside the verdict and kept in the record' {
  $j = @($p99Over) | ConvertTo-Json -Depth 8 | ConvertFrom-Json
  $p99Over.MachineState -match 'GPU share through the flight 4\.6% mean.*decides nothing' -and @($j.GpuShare.Samples).Count -eq 5
}
# The switch: off by default, and every look of the flight's loop is inside it.
$ast = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'frame-budget.ps1'), [ref]$null, [ref]$null)
$switch = $ast.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'GpuShare' }
$reads = @($ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq 'Read-GpuOthersShare' }, $true))
function Test-InsideSwitch($node) {
  for ($p = $node.Parent; $p; $p = $p.Parent) {
    if ($p -is [System.Management.Automation.Language.IfStatementAst] -and ($p.Clauses | Where-Object { $_.Item1.Extent.Text -eq '$GpuShare' })) { return $true }
  }
  return $false
}
Test-That 'the sampling is a switch, off by default, and with it off nothing is sampled' {
  $switch -and $switch.StaticType -eq [switch] -and $null -eq $switch.DefaultValue -and $reads.Count -ge 1 -and
    -not ($reads | Where-Object { -not (Test-InsideSwitch $_) })
}

Write-Host 'a common rise in the flight''s own records (T230): recorded, deciding nothing'
# A flight's records as Read-FramePasses gives them: three timed passes of 0.3, 0.05 and 1.65 ms, one
# (`sw`) that never runs, and the sum of the four, 2.0 ms. `change` edits a frame's passes before the
# sum is taken, so a rise of 1.1 ms in each of the three is 3.3 ms in `total`, which must not be judged
# beside them.
function New-PassFrames([int]$n, [scriptblock]$change = { }, [int]$repeat = 0) {
  $frames = for ($i = 0; $i -lt $n; $i++) {
    $p = @{ cull = 0.3; hw = 0.05; resolve = 1.65; sw = 0.0 }
    & $change $i $p
    $p['total'] = [double]$p['cull'] + [double]$p['hw'] + [double]$p['resolve'] + [double]$p['sw']
    [pscustomobject]@{ Repeat = $repeat; Frame = $i; Passes = $p }
  }
  return , @($frames)
}
function Add-Rise($p, [double]$cull, [double]$hw = $cull, [double]$resolve = $cull) { $p['cull'] += $cull; $p['hw'] += $hw; $p['resolve'] += $resolve }
function New-Row([string]$line, [string]$stat, [double]$measured, [double]$limit) {
  [pscustomobject]@{ Line = $line; Stat = $stat; Budget = 0.0; Measured = $measured; Limit = $limit; Over = ($measured -gt $limit) }
}
function Test-Near($a, [double]$b) { $null -ne $a -and [math]::Abs($a - $b) -lt 1e-9 }

# Every pass spread over 10% of itself: the resolve's rise is at most 0.08 ms and the total's 0.1.
$c = Get-CommonRise -Frames (New-PassFrames 200 { param($i, $p) $j = 1.0 + 0.1 * (($i * 37) % 100) / 100.0; foreach ($k in 'cull', 'hw', 'resolve') { $p[$k] *= $j } })
Test-That 'a steady flight has no common rise and says so' {
  $c.Why -eq '' -and $c.Read -eq 200 -and $c.Common -eq 0 -and $c.Runs -eq 0 -and $null -eq $c.MedianMs -and $c.OnePassUp -eq 0 -and
    $c.TotalUp -eq 0 -and $null -eq $c.TotalUpMedianMs -and @(Format-CommonRise $c).Count -eq 1 -and (Format-CommonRise $c) -match 'recorded, decides nothing.*no frame of 200 has every pass up alike'
}
Test-That 'the judged passes are the timed ones and neither a sum nor a pass that never runs' { ($c.Passes -join ' ') -eq 'cull hw resolve' }

# 21 frames of 1,000 up in every pass: 100 to 109 and 700 by 1.1 ms, 400 to 409 by 1.6. The cull's p99
# lies at 989.01 of its sorted frames, between the last 1.4 (index 989) and the first 1.9: 1.405.
$bursts = New-PassFrames 1000 { param($i, $p) if (($i -ge 100 -and $i -lt 110) -or $i -eq 700) { Add-Rise $p 1.1 } elseif ($i -ge 400 -and $i -lt 410) { Add-Rise $p 1.6 } }
$overRows = @((New-Row 'gpu_ms.cull' 'median' 0.3 0.38), (New-Row 'gpu_ms.cull' 'p99' 1.405 0.58),
              (New-Row 'gpu_ms.resolve' 'median' 1.65 1.6), (New-Row 'gpu_ms.resolve' 'p99' 2.755 2.5),
              (New-Row 'gpu_ms.hw' 'median' 0.05 0.1), (New-Row 'gpu_ms.hw' 'p99' 0.05 0.5),
              (New-Row 'cpu_ms' 'median' 0.5 0.7), (New-Row 'cpu_ms' 'p99' 3.0 2.0))
$c = Get-CommonRise -Frames $bursts -Rows $overRows
Test-That 'bursts in every pass are counted with their size and their runs' {
  $c.Common -eq 21 -and (Test-Near $c.MedianMs 1.1) -and (Test-Near $c.LargestMs 1.6) -and $c.Runs -eq 3 -and $c.LongestRun -eq 10 -and
    $c.OnePassUp -eq 0 -and $c.SomePassesUp -eq 0 -and $c.EveryPassUpUnlike -eq 0
}
# The sum of three passes: 3.3 ms on eleven of the 21 frames and 4.8 on ten, the eleventh the median.
Test-That 'the total is up by every pass''s rise on the same frames' { $c.TotalUp -eq 21 -and (Test-Near $c.TotalUpMedianMs 3.3) }
Test-That 'a GPU line over on its p99 alone has its p99 without them and no other line has' {
  $c.Lines.Count -eq 1 -and $c.Lines[0].Line -eq 'gpu_ms.cull' -and (Test-Near $c.Lines[0].P99 1.405) -and (Test-Near $c.Lines[0].Without 0.3) -and $c.Lines[0].Limit -eq 0.58
}
Test-That 'both are said beside the verdict under a name that says it is a record' {
  $said = @(Format-CommonRise $c)
  $said.Count -eq 2 -and $said[0] -match '\(2\.1%\) have every pass up alike, by 1\.100 ms at the median and 1\.600 at most, in 3 runs, the longest 10' -and
    $said[1] -match '^common rise \(recorded, decides nothing\): gpu_ms\.cull p99 1\.405 ms would be 0\.300 .* limit 0\.580$'
}
# The tool prints them before it writes report.json, so a block the words cannot be made from (here one
# with no `Common`) is a line and never a throw.
Test-That 'words that cannot be made are one line that says so' {
  $said = @(Get-CommonRiseLines ([pscustomobject]@{ Why = '' }))
  $said.Count -eq 1 -and $said[0] -match '^common rise \(recorded, decides nothing\): its words could not be made: .*Common'
}
Test-That 'and words that can be are printed as they are and by that function alone' {
  $calls = @($ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] }, $true) | ForEach-Object { $_.GetCommandName() })
  (@(Get-CommonRiseLines $c) -join "`n") -ceq (@(Format-CommonRise $c) -join "`n") -and @($calls -eq 'Get-CommonRiseLines').Count -eq 1 -and $calls -notcontains 'Format-CommonRise'
}

# The resolve alone 1.1 ms slower on 30 frames: its own slowing, and its p99 keeps it.
$c = Get-CommonRise -Frames (New-PassFrames 1000 { param($i, $p) if ($i -lt 30) { Add-Rise $p 0 0 1.1 } }) -Rows @((New-Row 'gpu_ms.resolve' 'median' 1.65 1.9), (New-Row 'gpu_ms.resolve' 'p99' 2.75 2.5))
Test-That 'one pass alone slow is no common rise and its p99 stands' {
  $c.Common -eq 0 -and $c.OnePassUp -eq 30 -and $c.Lines.Count -eq 1 -and (Test-Near $c.Lines[0].P99 2.75) -and (Test-Near $c.Lines[0].Without 2.75) -and @(Format-CommonRise $c).Count -eq 1
}
Test-That 'the frames with one pass up name the pass and its rise in the judged passes'' order and the total holds it once' {
  (@($c.OnePassUpBy.Keys) -join ' ') -eq 'cull hw resolve' -and $c.OnePassUpBy['resolve'].Frames -eq 30 -and (Test-Near $c.OnePassUpBy['resolve'].MedianMs 1.1) -and
    $c.OnePassUpBy['cull'].Frames -eq 0 -and $null -eq $c.OnePassUpBy['cull'].MedianMs -and $c.TotalUp -eq 30 -and (Test-Near $c.TotalUpMedianMs 1.1)
}
Test-That 'and the line says both' {
  (Format-CommonRise $c) -match 'one pass alone up 0\.3 ms or more on 30 \(most in resolve: 30, by 1\.100 ms at the median\), several on 0, every pass by unlike amounts on 0; of all, total up so on 30, by 1\.100 ms at the median$'
}
# A hold in a zone no judged pass has: the shadow maps' own draw is in `shadow`, a sum, and in `total`.
$drawn = New-PassFrames 200
foreach ($f in $drawn) { $by = if ($f.Frame -lt 5) { 1.9 } else { 0.8 }; $f.Passes['shadow'] = $by; $f.Passes['total'] += $by }
$c = Get-CommonRise -Frames $drawn
Test-That 'a hold in no judged pass is in the total''s count and in no other' {
  $c.Passes.Count -eq 3 -and ($c.Common + $c.OnePassUp + $c.SomePassesUp + $c.EveryPassUpUnlike) -eq 0 -and $c.TotalUp -eq 5 -and (Test-Near $c.TotalUpMedianMs 1.1)
}
# A frame dearer by a factor rises by what each pass costs: 0.15, 0.025 and 0.825 ms at 1.5 times (one
# pass over the floor), 2.4, 0.4 and 13.2 at nine times (all three, unlike).
$c = Get-CommonRise -Frames (New-PassFrames 200 { param($i, $p) $by = if ($i -lt 10) { 1.5 } elseif ($i -lt 20) { 9.0 } else { 1.0 }; foreach ($k in 'cull', 'hw', 'resolve') { $p[$k] *= $by } })
Test-That 'every pass slower by one factor is no common rise' {
  $c.Common -eq 0 -and $c.OnePassUp -eq 10 -and $c.EveryPassUpUnlike -eq 10 -and $c.OnePassUpBy['resolve'].Frames -eq 10 -and (Test-Near $c.OnePassUpBy['resolve'].MedianMs 0.825)
}
# The band about 1.1 ms is 0.55 to 1.65; the floor is 0.3. Frame 80 has two of the three passes up: its
# size is 1.1 and its least rise 0. The total is up by 3.3, 2.8, 0.87 and 2.2 ms on the four frames.
$c = Get-CommonRise -Frames (New-PassFrames 200 { param($i, $p) switch ($i) { 50 { Add-Rise $p 0.56 1.1 1.64 } 60 { Add-Rise $p 0.5 1.1 1.2 } 70 { Add-Rise $p 0.29 } 80 { Add-Rise $p 1.1 0 1.1 } } })
Test-That 'like is within half the size either way and a rise under the floor is none' {
  $c.Common -eq 1 -and (Test-Near $c.MedianMs 1.1) -and $c.EveryPassUpUnlike -eq 1 -and $c.OnePassUp -eq 0 -and $c.SomePassesUp -eq 1 -and
    $c.TotalUp -eq 4 -and (Test-Near $c.TotalUpMedianMs 2.5)
}
# Four timed passes. On frames 0 to 9 two are up by 1.1 ms: the size is the middle of 0, 0, 1.1 and 1.1,
# 0.55, which is over the floor, so it is the least rise, 0, that keeps the frame from being common. On
# frames 20 to 24 three are up and the fourth is not, which is no common rise either. A size is given
# for a common rise alone, so frame 40 shows it: up by 0.4, 0.4, 0.7 and 0.7, all four alike, the middle
# the same 0.55. The total is up by 2.2 ms on eleven of the sixteen frames and by 3.3 on five.
$four = New-PassFrames 200 { param($i, $p)
  $p['sw'] = 0.2
  if ($i -lt 10) { Add-Rise $p 1.1 0 1.1 } elseif ($i -ge 20 -and $i -lt 25) { Add-Rise $p 1.1 } elseif ($i -eq 40) { Add-Rise $p 0.4 0.4 0.7; $p['sw'] += 0.7 }
}
$c = Get-CommonRise -Frames $four
Test-That 'half the passes up is no common rise though the middle of the rises is over the floor' {
  ($c.Passes -join ' ') -eq 'cull hw resolve sw' -and $c.Common -eq 1 -and $c.SomePassesUp -eq 15 -and $c.OnePassUp -eq 0 -and $c.EveryPassUpUnlike -eq 0 -and
    (Test-Near $four[100].Passes['total'] 2.2) -and $c.TotalUp -eq 16 -and (Test-Near $c.TotalUpMedianMs 2.2)
}
Test-That 'and with an even count of passes the size is midway between the two middle rises' { Test-Near $c.MedianMs 0.55 }
# Three repeats of 100 frames with a burst in the second alone: a frame's figure is its repeats' median.
$repeats = @((New-PassFrames 100)) + @((New-PassFrames 100 { param($i, $p) if ($i -ge 50 -and $i -lt 55) { Add-Rise $p 1.1 } } 1)) + @((New-PassFrames 100 { } 2))
$c = Get-CommonRise -Frames $repeats -Rows @((New-Row 'gpu_ms.cull' 'median' 0.3 0.38), (New-Row 'gpu_ms.cull' 'p99' 0.6 0.58))
Test-That 'the p99 taken again is over the repeats'' medians as the summary''s is' {
  $c.Frames -eq 300 -and $c.Common -eq 5 -and $c.Runs -eq 1 -and $c.LongestRun -eq 5 -and (Test-Near $c.Lines[0].P99 0.3) -and (Test-Near $c.Lines[0].Without 0.3)
}
$c = Get-CommonRise -Frames (New-PassFrames 99 { param($i, $p) if ($i -lt 2) { Add-Rise $p 1.1 } }) -Rows $overRows
Test-That 'too few frames is no reading and says why' {
  $null -eq $c.Common -and $null -eq $c.OnePassUpBy -and $null -eq $c.TotalUp -and $c.Lines.Count -eq 0 -and $c.Why -match '^99 frames read' -and (Format-CommonRise $c) -match 'decides nothing\): absent: 99 frames read'
}
$c = Get-CommonRise -Frames (New-PassFrames 200 { param($i, $p) $p.Remove('resolve') })
Test-That 'two timed passes are too few for a rise to be common to' { $null -eq $c.Common -and $c.Why -match '^2 timed passes' }
# Four frames: three up in every pass, of which one lacks a pass, one has it null and one is whole; and
# one with no passes at all.
$holes = New-PassFrames 200 { param($i, $p) if ($i -in 10, 20, 40) { Add-Rise $p 1.1 }; if ($i -eq 10) { $p.Remove('hw') }; if ($i -eq 20) { $p['hw'] = $null } }
$holes[30].Passes = $null
$c = Get-CommonRise -Frames $holes
Test-That 'a record with a pass missing or null is not read and never counts' { $c.Frames -eq 200 -and $c.Read -eq 197 -and $c.Common -eq 1 -and $c.Runs -eq 1 }
Test-That 'a flight with no record and one that could not be read are blocks that say so' {
  $none = Get-CommonRise -Frames @(); $lost = Get-CommonRise -Absent 'the disk went'
  $none.Why -match 'no frame record' -and $null -eq $none.Common -and $lost.Why -eq 'the disk went' -and -not $none.Decides -and -not $lost.Decides
}
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -total 3.0 -quiet $false)
Test-That 'over on a busy machine is inconclusive, not a failure' { $r.Verdict -eq 'busy' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -quiet $false)
Test-That 'within budget on a busy machine is a pass: an upper bound under the limit is under it' { $r.Verdict -eq 'pass' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -total 9.0 -device 'Another GPU')
Test-That 'another adapter''s run is skipped whatever it measured' { $r.Verdict -eq 'device' }
$s = New-Summary
$s.gpu_ms.PSObject.Properties.Remove('cull')
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary $s
Test-That 'a summary without a budgeted pass is malformed, and says which' { $r.Verdict -eq 'malformed' -and ($r.Missing -contains 'gpu_ms.cull.median') }
Test-That 'the machine state is one line with the session and both ends' { (Format-MachineState (New-Summary)) -match '^quiet, session locked \(start 3\.0% others, GPU 2%; end 4\.0% others, GPU 5%\)$' }
# The end sample engine-view reads again after nvidia-smi's period when its first reading was the
# flight's own last frames (bench.md, "The end sample is read after the run's own work"): the
# summary's `quiet` is engine-view's, and the line names the reading it set aside.
$s = New-Summary
$s.machine_state.end | Add-Member -NotePropertyName gpu_own_tail_pct -NotePropertyValue 97
Test-That 'an end sample read past the flight''s own tail says what it set aside' { (Format-MachineState $s) -match '^quiet, session locked \(start 3\.0% others, GPU 2%; end 4\.0% others, GPU 5% \(own tail 97%\)\)$' }

Write-Host 'the session state (T161): a locked card and an unlocked one are two cards'
Test-That 'locked at both ends is locked' { (Get-SessionState -Summary (New-Summary -session 'locked')) -eq 'locked' }
Test-That 'unlocked at both ends is unlocked' { (Get-SessionState -Summary (New-Summary -session 'unlocked')) -eq 'unlocked' }
Test-That 'locked at one end and unlocked at the other is changed' { (Get-SessionState -Summary (New-Summary -session 'changed')) -eq 'changed' }
Test-That 'nulls at both ends are unknown' { (Get-SessionState -Summary (New-Summary -session 'unknown')) -eq 'unknown' }
$s = New-Summary -session 'unlocked'
$s.machine_state.end.session_locked = $null
Test-That 'one end known and the other null is the known one' { (Get-SessionState -Summary $s) -eq 'unlocked' }
$s = New-Summary
$s.PSObject.Properties.Remove('machine_state')
Test-That 'a summary with no machine state is unknown' { (Get-SessionState -Summary $s) -eq 'unknown' }
$s = New-Summary
$s.machine_state.start.PSObject.Properties.Remove('session_locked')
$s.machine_state.end.PSObject.Properties.Remove('session_locked')
Test-That 'and so is one written before the field existed' { (Get-SessionState -Summary $s) -eq 'unknown' }

$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -session 'locked')
Test-That 'a locked flight is held to the locked budget and says so' { $r.Verdict -eq 'pass' -and $r.Session -eq 'locked' -and $r.Compared -eq 'the locked baseline of 2026-10-07' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -session 'unlocked' -total 1.0)
Test-That 'an unlocked flight of a run with no unlocked budget is compared with nothing, and says what the run holds' {
  $r.Verdict -eq 'nobaseline' -and $r.Rows.Count -eq 0 -and $r.MachineState -match 'no unlocked baseline \(it holds: locked \(2026-10-07\)\)' -and $r.MachineState -match '-Rebaseline'
}
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -session 'unlocked' -total 9.0)
Test-That 'however far over the locked numbers it reads: never held to the other state''s budget' { $r.Verdict -eq 'nobaseline' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -session 'changed')
Test-That 'a flight whose session changed is compared with nothing' { $r.Verdict -eq 'session' -and $r.MachineState -match 'two cards' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -session 'unknown')
Test-That 'and so is one that does not record it' { $r.Verdict -eq 'session' -and $r.MachineState -match 'does not record' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -session 'unlocked' -device 'Another GPU')
Test-That 'another adapter is skipped before the session is asked' { $r.Verdict -eq 'device' }

# Both states side by side: the locked card's 3.0 ms and the unlocked card's 1.0 ms.
$both = New-Budget
$both.runs[0].budgets = [pscustomobject]@{ locked = (New-Set -total 3.0 -cull 0.4); unlocked = (New-Set -total 1.0 -cull 0.05 -date '2026-11-17') }
$r2 = $both.runs[0]
Test-That 'a file holding both states reads' { try { Assert-FrameBudget $both; $true } catch { Write-Host "       $($_.Exception.Message)"; $false } }
$r = Test-FrameBudgetRun -Budget $both -Run $r2 -Summary (New-Summary -session 'locked' -total 2.0 -cull 0.3)
Test-That 'a locked 2.0 ms passes the locked 3.0' { $r.Verdict -eq 'pass' -and $r.Compared -match 'locked' }
$r = Test-FrameBudgetRun -Budget $both -Run $r2 -Summary (New-Summary -session 'unlocked' -total 2.0 -cull 0.3)
Test-That 'the same numbers unlocked are over the unlocked 1.0, naming its baseline' {
  $r.Verdict -eq 'over' -and (Row $r 'gpu_ms.total' 'median').Over -and (Row $r 'gpu_ms.total' 'median').Budget -eq 1.0 -and $r.Compared -eq 'the unlocked baseline of 2026-11-17'
}
$r = Test-FrameBudgetRun -Budget $both -Run $r2 -Summary (New-Summary -session 'unlocked' -total 1.0 -totalP99 2.0 -cull 0.05)
Test-That 'and the unlocked card''s own numbers pass it' { $r.Verdict -eq 'pass' }

Write-Host 'the measurement rule (ADR-0064): only a native measurement is a cost'
# A summary as engine-view writes it since the rule: the block, and for anything but a native
# measurement a null `gpu_ms` with the times under `reconstructed`.
function Add-Block($summary, [string]$provider = 'off', [int]$iw = 1920, [int]$ih = 1080, [bool]$inputs = $false) {
  $summary | Add-Member -NotePropertyName reconstruction -NotePropertyValue ([pscustomobject]@{
    provider = $provider; mode = $(if ($iw -eq 1920) { 'native' } else { 'ratio' }); inputs = $inputs
    internal_width = $iw; internal_height = $ih; output_width = 1920; output_height = 1080 })
  $summary
}
function Move-Times($summary) {
  $summary | Add-Member -NotePropertyName reconstructed -NotePropertyValue ([pscustomobject]@{ gpu_ms = $summary.gpu_ms })
  $summary.gpu_ms = $null
  $summary
}
Test-That 'a summary written before the block existed is native' { $null -eq (Get-ReconstructionRefusal -Summary (New-Summary)) }
Test-That 'a native summary with the block is native' { $null -eq (Get-ReconstructionRefusal -Summary (Add-Block (New-Summary))) }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Add-Block (New-Summary))
Test-That 'and is compared as it always was' { $r.Verdict -eq 'pass' -and $r.Rows.Count -eq 6 }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Add-Block (New-Summary) -inputs $true)
Test-That 'the inputs on with no provider is still a native measurement: the motion pass is in its cost' { $r.Verdict -eq 'pass' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Move-Times (Add-Block (New-Summary -total 0.1) -provider 'engine'))
Test-That 'a provider on is refused, though its numbers would pass' { $r.Verdict -eq 'reconstructed' -and $r.Rows.Count -eq 0 -and $r.MachineState -match 'engine, 1920x1080 -> 1920x1080' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Move-Times (Add-Block (New-Summary -total 0.1) -iw 1280 -ih 720))
Test-That 'an internal size below the output''s is refused with no provider named' { $r.Verdict -eq 'reconstructed' -and $r.MachineState -match '1280x720 -> 1920x1080' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Add-Block (New-Summary -total 0.1) -provider 'engine')
Test-That 'a writer that left the times in `gpu_ms` beside a provider is refused all the same' { $r.Verdict -eq 'reconstructed' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Move-Times (Add-Block (New-Summary)))
Test-That 'and one whose block says native but whose times are under `reconstructed`' { $r.Verdict -eq 'reconstructed' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary (Move-Times (Add-Block (New-Summary -device 'Another GPU') -provider 'engine'))
Test-That 'the refusal comes before the adapter''s skip' { $r.Verdict -eq 'reconstructed' }
Test-That 'a budget is never set from one' {
  try { Set-FrameBudgetBaseline -Run (New-Budget).runs[0] -Summary (Move-Times (Add-Block (New-Summary) -provider 'engine')) -By 'me' -Reason 'a reason' | Out-Null; $false } catch { $_.Exception.Message -match 'ADR-0064' }
}

Write-Host 'the gate over every run'
function V([string]$v) { [pscustomobject]@{ Verdict = $v } }
Test-That 'a refused summary is 5, its own code, whatever else the gate holds' {
  (Get-FrameBudgetExitCode -Results @((V 'pass'), (V 'reconstructed'))) -eq 5 -and (Get-FrameBudgetExitCode -Results @((V 'over'), (V 'reconstructed'), (V 'device'))) -eq 5
}
Test-That 'all pass is 0' { (Get-FrameBudgetExitCode -Results @((V 'pass'), (V 'pass'))) -eq 0 }
Test-That 'one over is 1' { (Get-FrameBudgetExitCode -Results @((V 'pass'), (V 'over'))) -eq 1 }
Test-That 'a failed run is 1' { (Get-FrameBudgetExitCode -Results @((V 'failed'))) -eq 1 }
Test-That 'over on a quiet machine wins over busy' { (Get-FrameBudgetExitCode -Results @((V 'busy'), (V 'over'))) -eq 1 }
Test-That 'only busy overs are 4' { (Get-FrameBudgetExitCode -Results @((V 'pass'), (V 'busy'))) -eq 4 }
Test-That 'nothing on the budget''s machine is 3' { (Get-FrameBudgetExitCode -Results @((V 'device'), (V 'device'))) -eq 3 }
Test-That 'a skipped run beside passing ones does not fail the gate' { (Get-FrameBudgetExitCode -Results @((V 'device'), (V 'pass'))) -eq 0 }
Test-That 'a run compared with nothing is 6, its own code' {
  (Get-FrameBudgetExitCode -Results @((V 'pass'), (V 'nobaseline'))) -eq 6 -and (Get-FrameBudgetExitCode -Results @((V 'session'))) -eq 6
}
Test-That 'below a failure and a refusal, above a busy over' {
  (Get-FrameBudgetExitCode -Results @((V 'nobaseline'), (V 'over'))) -eq 1 -and (Get-FrameBudgetExitCode -Results @((V 'nobaseline'), (V 'reconstructed'))) -eq 5 -and
  (Get-FrameBudgetExitCode -Results @((V 'busy'), (V 'nobaseline'))) -eq 6
}
Test-That 'a run completed by a pair is a pass, and one a steady pair finds dearer is 1 (T253)' {
  (Get-FrameBudgetExitCode -Results @((V 'pass'), (V 'paired'))) -eq 0 -and (Get-FrameBudgetExitCode -Results @((V 'paired'), (V 'pair-over'))) -eq 1 -and
  (Get-FrameBudgetExitCode -Results @((V 'paired'), (V 'busy'))) -eq 4
}

Write-Host 'engine-view''s arguments'
$argv = Get-FrameBudgetArgs -Run $run -Root 'R:' -Jsonl 'out.jsonl' -WaitQuiet 600
Test-That 'offscreen, the benchmark, the size, the repeats, the run''s flags and the wait' {
  ($argv -join ' ') -eq ('--scene ' + [IO.Path]::Combine('R:', $run.scene) + ' --camera-path ' + [IO.Path]::Combine('R:', $run.path) +
                         ' --offscreen --benchmark out.jsonl --width 1920 --height 1080 --repeat 1 --warmup 30 --shadows csm --wait-quiet 600')
}
$wide = $run.PSObject.Copy()
$wide.views = 'surround3'
Test-That 'a surround run names its views' { ((Get-FrameBudgetArgs -Run $wide -Root 'R:' -Jsonl 'o').IndexOf('surround3')) -gt 0 }
Test-That 'a derived-data root, when one is named (a pair names one for both sides), comes last' {
  $d = Get-FrameBudgetArgs -Run $run -Root 'R:' -Jsonl 'o' -Ddc 'D:\one-root'
  ($d[-2] -eq '--ddc') -and ($d[-1] -eq 'D:\one-root') -and -not ((Get-FrameBudgetArgs -Run $run -Root 'R:' -Jsonl 'o') -contains '--ddc')
}

Write-Host 'a re-baseline'
$copy = (New-Budget).runs[0]
Test-That 'refuses no reason' { try { Set-FrameBudgetBaseline -Run $copy -Summary (New-Summary) -By 'me' -Reason ' ' | Out-Null; $false } catch { $true } }
$after = Set-FrameBudgetBaseline -Run $copy -Summary (New-Summary -total 2.4567 -totalP99 4.4444) -By 'me' -Reason 'the sky got a second pass' -Commit 'abc1234' -Date '2026-10-08'
$set = $after.budgets.locked
Test-That 'takes the measured numbers to the microsecond' { $set.gpu_ms.total.median -eq 2.457 -and $set.gpu_ms.total.p99 -eq 4.444 }
Test-That 'takes every pass the run timed and leaves out the ones it did not' { $null -ne $set.gpu_ms.hw -and $null -eq $set.gpu_ms.PSObject.Properties['sw'] }
Test-That 'records who, when, why, the commit, the device, the session and the machine' {
  $set.baseline.by -eq 'me' -and $set.baseline.reason -eq 'the sky got a second pass' -and $set.baseline.commit -eq 'abc1234' -and
  $set.baseline.date -eq '2026-10-08' -and $set.baseline.device -eq 'Test GPU 9000' -and $set.baseline.session -eq 'locked' -and $set.baseline.machine_state -match '^quiet, session locked'
}
$b2 = New-Budget
$b2.runs = @($after)
Test-That 'and the result is a budget the gate reads' { try { Assert-FrameBudget $b2; $true } catch { $false } }
$beside = Set-FrameBudgetBaseline -Run (New-Budget).runs[0] -Summary (New-Summary -session 'unlocked' -total 1.1 -totalP99 1.9 -cull 0.04) -By 'me' -Reason 'the unlocked card' -Date '2026-11-17'
Test-That 'an unlocked flight takes the unlocked budget beside the locked one and leaves the locked alone' {
  $beside.budgets.unlocked.gpu_ms.total.median -eq 1.1 -and $beside.budgets.unlocked.baseline.session -eq 'unlocked' -and
  $beside.budgets.locked.gpu_ms.total.median -eq 2.0 -and $beside.budgets.locked.baseline.date -eq '2026-10-07'
}
Test-That 'a flight whose session changed is never a baseline' {
  try { Set-FrameBudgetBaseline -Run (New-Budget).runs[0] -Summary (New-Summary -session 'changed') -By 'me' -Reason 'a reason' | Out-Null; $false } catch { $_.Exception.Message -match 'changed' }
}
Test-That 'nor one that does not record it' {
  try { Set-FrameBudgetBaseline -Run (New-Budget).runs[0] -Summary (New-Summary -session 'unknown') -By 'me' -Reason 'a reason' | Out-Null; $false } catch { $_.Exception.Message -match 'unknown' }
}

Write-Host 'the frame thread''s two modes: said, never judged (T221)'
# A flight's per-frame cpu_ms as this machine draws them: a fast mode spread over 15% above `fast`,
# and `share` of the frames in stretches of a slow mode 2.5 to 2.85 times dearer (bench.md, "The
# frame thread's two modes"). Deterministic: the spread is a function of the frame's index. `add`
# is a cost on the frames `regressed` names (a frame index to a bool), on top of either mode.
function New-Frames([double]$fast, [double]$share, [int]$n = 2000, [double]$add = 0.0, [scriptblock]$regressed = { $false }) {
  $slowEvery = if ($share -gt 0) { [int][math]::Round(1.0 / $share * 10) } else { 0 }
  $frames = [double[]]::new($n)
  for ($i = 0; $i -lt $n; $i++) {
    $jitter = (($i * 37) % 100) / 100.0
    # Stretches: ten frames in each block of `slowEvery` are slow, so the share is 10 / slowEvery.
    $slow = $slowEvery -gt 0 -and ($i % $slowEvery) -lt 10
    $frames[$i] = if ($slow) { $fast * (2.5 + 0.35 * $jitter) } else { $fast * (1.0 + 0.15 * $jitter) }
    if (& $regressed $i) { $frames[$i] += $add }
  }
  return , $frames
}
function Get-WholeMedian([double[]]$frames) { $s = [double[]]$frames.Clone(); [Array]::Sort($s); $s[[int][math]::Floor($s.Count / 2)] }
$m = Get-CpuModes -Frames (New-Frames 0.5 0.5)
Test-That 'the modes are told apart as numbers: the share, the fast median, the slow median' {
  $m.SlowShare -is [double] -and [math]::Abs($m.SlowShare - 0.5) -lt 0.01 -and $m.FastMedian -ge 0.5 -and $m.FastMedian -le 0.575 -and $m.SlowMedian -ge 1.25
}
Test-That 'a flight with no slow frame has its fast median as its median, and no slow mode' {
  $m0 = Get-CpuModes -Frames (New-Frames 0.5 0.0); $m0.SlowShare -eq 0 -and $m0.FastMedian -eq $m0.WholeMedian -and $null -eq $m0.SlowMedian
}
Test-That 'and a flight with no frame records has none' { $null -eq (Get-CpuModes -Frames @()) }

# The overlook's level: its unlocked cpu_ms median, 0.091 ms, so the limit is 0.091 x 1.25 + 0.1 =
# 0.21375 ms, and a fast mode of 0.095 to 0.109 ms as the overlook flies. A judge that held the
# fast mode's median would pass every one of these regressions (T221's review): each is over on a
# quiet machine because the whole median is judged, the records given or not.
$ov = New-Budget
$ov.runs[0].budgets.locked.cpu_ms.median = 0.091
$ovRun = $ov.runs[0]
$ovLimit = 0.091 * 1.25 + 0.1
function Test-Regression([string]$what, [double[]]$frames) {
  $whole = Get-WholeMedian $frames
  $r = Test-FrameBudgetRun -Budget $ov -Run $ovRun -Summary (New-Summary -cpu $whole) -Frames $frames
  Test-That $what { $whole -gt $ovLimit -and $r.Verdict -eq 'over' -and (Row $r 'cpu_ms' 'median').Over -and (Row $r 'cpu_ms' 'median').Measured -eq $whole }
}
Test-Regression 'a cost of 0.15 ms on every second frame at the overlook''s level is over' `
  (New-Frames 0.095 0.0 -add 0.15 -regressed { param($i) $i % 2 -eq 1 })
Test-Regression 'the same on every third frame, where the machine''s slow share puts the whole median over, is over' `
  (New-Frames 0.095 0.3 -add 0.15 -regressed { param($i) $i % 3 -eq 2 })
$bimodal = [double[]]::new(2000)
for ($i = 0; $i -lt 2000; $i++) { $bimodal[$i] = if (($i % 20) -lt 9) { 0.05 + 0.002 * (($i * 37) % 10) / 10.0 } else { 0.25 + 0.002 * (($i * 37) % 10) / 10.0 } }
Test-Regression 'a flight of 45% frames at 0.05 ms and 55% at 0.25 ms against the overlook''s limit is over' $bimodal
Test-Regression 'a regression on 70% of the frames is over, not inconclusive' `
  (New-Frames 0.095 0.0 -add 0.15 -regressed { param($i) ($i % 10) -lt 7 })

# What the modes are for: said beside a verdict, never moving it. The same summaries with and without
# their records give the same verdict and the same rows, across passes, overs and a busy machine.
$same = $true
$cases = @(
  @{ frames = (New-Frames 0.095 0.0); quiet = $true }
  @{ frames = (New-Frames 0.095 0.53); quiet = $true }
  @{ frames = (New-Frames 0.095 0.2); quiet = $false }
  @{ frames = (New-Frames 0.095 0.0 -add 0.15 -regressed { param($i) $i % 2 -eq 1 }); quiet = $false }
  @{ frames = $bimodal; quiet = $true }
)
foreach ($c in $cases) {
  $s = New-Summary -cpu (Get-WholeMedian $c.frames) -quiet $c.quiet
  $with = Test-FrameBudgetRun -Budget $ov -Run $ovRun -Summary $s -Frames $c.frames
  $without = Test-FrameBudgetRun -Budget $ov -Run $ovRun -Summary $s
  $same = $same -and $with.Verdict -eq $without.Verdict -and $with.Rows.Count -eq $without.Rows.Count -and $null -ne $with.Modes -and $null -eq $without.Modes
  for ($k = 0; $k -lt $with.Rows.Count; $k++) {
    $same = $same -and $with.Rows[$k].Measured -eq $without.Rows[$k].Measured -and $with.Rows[$k].Over -eq $without.Rows[$k].Over
  }
}
Test-That 'the slow share and the modes are said and change no verdict and no row' { $same }
$r = Test-FrameBudgetRun -Budget $ov -Run $ovRun -Summary (New-Summary -cpu (Get-WholeMedian $cases[1].frames)) -Frames $cases[1].frames
$said = (Format-FrameBudgetReport -Results @($r) -Budget $ov) -join "`n"
Test-That 'a slow share over half puts the whole median over: over, and the report says the share' {
  $r.Verdict -eq 'over' -and $said -match 'slow share 5[23]\.\d%' -and $said -match 'whole median 0\.2\d\d ms judged'
}

Write-Host 'the frame thread pinned (T221)'
Test-That 'the rule takes the first logical CPU of the third core, from made-up counts' {
  (Get-FrameCpuChoice -Cores 18 -Logical 36) -eq 4 -and (Get-FrameCpuChoice -Cores 8 -Logical 8) -eq 2 -and
  (Get-FrameCpuChoice -Cores 64 -Logical 128) -eq 4 -and (Get-FrameCpuChoice -Cores 4 -Logical 16) -eq 8
}
Test-That 'and the last core of a smaller machine' { (Get-FrameCpuChoice -Cores 2 -Logical 4) -eq 2 -and (Get-FrameCpuChoice -Cores 1 -Logical 1) -eq 0 }
Test-That '-FrameCpu free is free, a number is that CPU, auto is the rule, and auto where no pin can be made is free' {
  (Resolve-FrameCpu 'free' 18 36) -eq -1 -and (Resolve-FrameCpu '7' 18 36) -eq 7 -and (Resolve-FrameCpu 'auto' 18 36) -eq 4 -and
  (Resolve-FrameCpu 'auto' 18 36 $false) -eq -1
}
Test-That 'and a CPU the machine does not have, or a word, is refused' {
  $a = try { Resolve-FrameCpu '36' 18 36; $false } catch { $true }
  $b = try { Resolve-FrameCpu 'fast' 18 36; $false } catch { $true }
  $a -and $b
}
$calm = New-Summary
$failed = [pscustomobject]@{ Asked = $true; Cpu = 4; Thread = 0; Applied = $false; Held = $false; Looks = 0; Why = 'OpenThread failed (5)' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary $calm -Pin $failed
Test-That 'a pin that could not be applied makes a passing flight inconclusive, and says so' {
  $r.Verdict -eq 'busy' -and $r.MachineState -match 'could not be pinned to CPU 4: OpenThread failed' -and $r.MachineState -match 'inconclusive' -and -not $r.Pin.Applied
}
$lost = [pscustomobject]@{ Asked = $true; Cpu = 4; Thread = 12; Applied = $true; Held = $false; Looks = 9; Why = 'a look found the mask at 0xffff' }
Test-That 'and so does one that did not hold' { (Test-FrameBudgetRun -Budget $b -Run $run -Summary $calm -Pin $lost).Verdict -eq 'busy' }
Test-That 'but an over on a quiet machine stays over, as a free flight is' { (Test-FrameBudgetRun -Budget $b -Run $run -Summary (New-Summary -total 2.26) -Pin $failed).Verdict -eq 'over' }
$held = [pscustomobject]@{ Asked = $true; Cpu = 4; Thread = 12; Applied = $true; Held = $true; Looks = 40; Why = '' }
$r = Test-FrameBudgetRun -Budget $b -Run $run -Summary $calm -Pin $held
Test-That 'a pin that held is judged as any flight, and the report records the CPU and that it held' {
  $r.Verdict -eq 'pass' -and $r.MachineState -match 'pinned to CPU 4, held \(40 looks\)' -and $r.Pin.Cpu -eq 4 -and $r.Pin.Held
}
# Which thread is pinned, and what a look says (T405), over made-up threads and masks: a thread that
# has ended is left out and the earliest start of the living is the one, an open that says the thread
# is gone is looked at again and a refusal is not, and a call that failed is not read as a mask.
$t0 = [datetime]'2026-12-22T01:00:00'
Test-That 'the thread to pin is the one that started first, wherever it stands in the list' {
  (Select-FrameThread @([pscustomobject]@{ Id = 12; Started = $t0.AddSeconds(2) }, [pscustomobject]@{ Id = 40; Started = $t0 }, [pscustomobject]@{ Id = 8; Started = $t0.AddSeconds(1) })).Id -eq 40
}
Test-That 'a thread that has ended is left out, and the first of the living is the one' {
  (Select-FrameThread @([pscustomobject]@{ Id = 4; Started = $null }, [pscustomobject]@{ Id = 12; Started = $t0.AddSeconds(2) }, [pscustomobject]@{ Id = 8; Started = $t0 })).Id -eq 8
}
Test-That 'and with no thread, or none alive, there is none to pin yet' {
  $null -eq (Select-FrameThread @()) -and $null -eq (Select-FrameThread @([pscustomobject]@{ Id = 4; Started = $null }))
}
function New-FakeThread([scriptblock]$start) { [pscustomobject]@{ Id = 4 } | Add-Member -MemberType ScriptMethod -Name get_StartTime -Value $start -PassThru }
Test-That 'a start time is read, and one that says its thread has exited is a thread that ended' {
  $alive = Get-ThreadStart (New-FakeThread { [datetime]'2026-12-22T01:00:00' })
  $ended = Get-ThreadStart (New-FakeThread { throw [InvalidOperationException]::new('the thread has exited') })
  $alive.Id -eq 4 -and $alive.Started -eq $t0 -and $ended.Id -eq 4 -and $null -eq $ended.Started
}
Test-That 'but one that is refused is an error, never a thread that ended' {
  try { Get-ThreadStart (New-FakeThread { throw [System.ComponentModel.Win32Exception]::new(5) }) | Out-Null; $false }
  catch { $_.Exception.GetBaseException() -is [System.ComponentModel.Win32Exception] }
}
Test-That 'an open that says the thread is gone (87) is looked at again, and access refused (5) or any other error is not' {
  (Test-ThreadGone 87) -and -not (Test-ThreadGone 5) -and -not (Test-ThreadGone 6) -and -not (Test-ThreadGone 0)
}
# A pin to CPU 4 (mask 0x10) that holds, and what one look makes of it.
function Get-Looked([uint64]$old, [int]$code, [bool]$exited) {
  $p = [pscustomobject]@{ Asked = $true; Cpu = 4; Thread = 12; Applied = $true; Held = $true; Looks = 0; Why = '' }
  Add-FramePinLook -Pin $p -Old ([UIntPtr]$old) -Code $code -Exited $exited
  $p
}
Test-That 'a look that finds the mask as set is counted and holds, and one that finds another is counted and does not' {
  $as = Get-Looked 0x10 0 $false
  $other = Get-Looked 0xffff 0 $false
  $as.Held -and $as.Looks -eq 1 -and $as.Why -eq '' -and -not $other.Held -and $other.Looks -eq 1 -and $other.Why -eq 'a look found the frame thread''s mask at 0xffff'
}
$noLook = Get-Looked 0 87 $false
Test-That 'a call that failed on a living process is no mask and no look: said with its error, and not held' {
  -not $noLook.Held -and $noLook.Looks -eq 0 -and $noLook.Why -eq 'a look could not be taken: SetThreadAffinityMask failed (87)' -and
    (Test-FrameBudgetRun -Budget $b -Run $run -Summary $calm -Pin $noLook).Verdict -eq 'busy'
}
Test-That 'and a look after the process has gone changes nothing, whatever the call returned' {
  $a = Get-Looked 0 5 $true
  $c = Get-Looked 0xffff 0 $true
  $a.Held -and $a.Looks -eq 0 -and $a.Why -eq '' -and $c.Held -and $c.Looks -eq 0 -and $c.Why -eq ''
}
if ($IsWindows) {
  # The plumbing on a real process with no device: a pwsh that waits on its standard input, its
  # first thread pinned and looked at (the mask found as set), then let go by closing that input.
  # The child lives until this case lets it go, never for a count of seconds (T404, 2026-12-22):
  # it used to sleep four, the pin's first call compiles its three imports before it looks for a
  # thread, and a look after the process has gone is not counted, so on a machine running three
  # suites the case could fail by the child's short life alone. A child whose parent dies reads the
  # end of its input and ends too. A failing case prints the pin's record and whether the child was
  # alive when it was let go, since the one failure seen printed nothing and its cause was not
  # shown: a thread of the child that ended while the tool chose one failed the pin as well, until
  # the tool looked again (T405).
  # test-child: direct, since the child gives no answer: the pin is what the case reads.
  $pinChildStart = [System.Diagnostics.ProcessStartInfo]::new((Get-Process -Id $PID).Path)
  foreach ($word in '-NoProfile', '-Command', '$null = [Console]::In.ReadLine()') { $pinChildStart.ArgumentList.Add($word) }
  $pinChildStart.UseShellExecute = $false
  $pinChildStart.RedirectStandardInput = $true
  $pinChildStart.CreateNoWindow = $true
  $child = [System.Diagnostics.Process]::Start($pinChildStart)
  $live = Set-FrameThreadPin -Process $child -Cpu 0
  Test-FrameThreadPin -Pin $live -Process $child
  Close-FrameThreadPin $live
  # The loop's second look (T405), on the same child: the module's own choice is stood in for, so the
  # first look chooses an id that names no thread (0), which the open answers as gone, and every
  # later look chooses from the child's real threads. The module is read again after it.
  & (Get-Module FrameBudget) {
    $script:RealSelect = ${function:Select-FrameThread}
    $script:ChoiceLooks = 0
    function script:Select-FrameThread([object[]]$Threads = @()) {
      $script:ChoiceLooks++
      if ($script:ChoiceLooks -eq 1) { return [pscustomobject]@{ Id = 0; Started = [datetime]::MinValue } }
      return & $script:RealSelect $Threads
    }
  }
  try {
    $again = Set-FrameThreadPin -Process $child -Cpu 0
    Close-FrameThreadPin $again
    $choiceLooks = & (Get-Module FrameBudget) { $script:ChoiceLooks }
  } finally { Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force }
  $pinChildLived = -not $child.HasExited
  $child.StandardInput.Close()
  $pinChildGone = $child.WaitForExit(60000)
  # A child that did not end holds this test's output open past the test's own end: it is the
  # case's own process, and the case ends it.
  if (-not $pinChildGone) { $child.Kill(); [void]$child.WaitForExit(10000) }
  $livePinned = $live.Applied -and $live.Held -and $live.Looks -eq 1 -and $live.Thread -gt 0
  Test-That 'a live process''s first thread is pinned, and a look finds the mask it was given' { $livePinned }
  if (-not $livePinned) {
    Write-Host ("       the pin's record: applied {0}, held {1}, looks {2}, thread {3}, why '{4}'; the child alive when let go: {5}" -f $live.Applied, $live.Held, $live.Looks, $live.Thread, $live.Why, $pinChildLived)
  }
  $againPinned = $again.Applied -and $again.Held -and $again.Thread -gt 0 -and $choiceLooks -ge 2
  Test-That 'an open that says the chosen thread is gone is not the answer: the tool looks again and pins one that is there' { $againPinned }
  if (-not $againPinned) {
    Write-Host ("       the second pin's record: applied {0}, held {1}, thread {2} (the first pin's {3}), why '{4}'; looks at the threads: {5}" -f $again.Applied, $again.Held, $again.Thread, $live.Thread, $again.Why, $choiceLooks)
  }
  Test-That 'and the process ends by itself once the case closes its input' { $pinChildGone }
  $late = Set-FrameThreadPin -Process $child -Cpu 0
  Close-FrameThreadPin $late
  Test-That 'a process that has gone has no thread to pin, and the pin says so' { -not $late.Applied -and $late.Thread -eq 0 -and $late.Why -eq 'the process had no thread to pin' }
}

Write-Host 'a busy flight judged by a pair (T253)'
# The test budget's locked total: median 2.0 (limit 2.25), p99 4.0 (limit 4.9). The pair's floor is
# the test's own: 3 % + 0.02 ms on a GPU median, none on a p99, so a p99 is never held by a pair.
function New-PairBudget {
  $pb = New-Budget
  $pb.tolerance | Add-Member -NotePropertyName pair -NotePropertyValue ([pscustomobject]@{
    gpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 3; ms = 0.02 } }; chain_most = 3 })
  $pb
}
# Four flights, previous, tip, tip, previous, each judged as one would be, then as a pair.
function Test-Pair($pb, $p1, $t1, $t2, $p2, $pins = $null) {
  $r0 = $pb.runs[0]
  $judge = { param($s, $i) $pin = if ($pins) { $pins[$i] } else { $null }; Test-FrameBudgetRun -Budget $pb -Run $r0 -Summary $s -Pin $pin }
  Test-FrameBudgetPair -Budget $pb -Run $r0 -TipResults @((& $judge $t1 1), (& $judge $t2 2)) -TipSummaries @($t1, $t2) `
    -PreviousResults @((& $judge $p1 0), (& $judge $p2 3)) -PreviousSummaries @($p1, $p2) -Against 'the test''s previous'
}
function Busy([double]$total, [double]$p99 = 4.0, [string]$session = 'locked') { New-Summary -total $total -totalP99 $p99 -quiet $false -session $session }
$pb = New-PairBudget
Test-That 'the flights fly previous, tip, tip, previous' { ((Get-PairOrder | ForEach-Object { "$($_.Side)-$($_.N)" }) -join ',') -eq 'previous-1,tip-1,tip-2,previous-2' }
Test-That 'after one unjudged warm-up flight of the previous binary, which is never a side' {
  $all = @(Get-PairFlights)
  (($all | ForEach-Object { "$($_.Side)-$($_.N):$($_.Exe):$($_.Judged)" }) -join ',') -eq 'warmup-0:previous:False,previous-1:previous:True,tip-1:tip:True,tip-2:tip:True,previous-2:previous:True'
}
Test-That 'and keep their records as <id>.<side>-<n>.jsonl' { (Split-Path -Leaf (Get-PairJsonl 'X' 'run' 'tip' 2)) -eq 'run.tip-2.jsonl' }
$floor = Get-PairFloor $pb 'gpu' 'median'
Test-That 'a line within the floor of a steady previous is within' { (Get-PairLineState -Previous @(2.40, 2.42) -Tip @(2.41, 2.44) -Floor $floor).State -eq 'within' }
Test-That 'one past it on steady sides is dearer, by the means' {
  $s = Get-PairLineState -Previous @(2.40, 2.42) -Tip @(2.60, 2.62) -Floor $floor
  $s.State -eq 'dearer' -and [math]::Abs($s.Difference - 0.2) -lt 1e-9 -and [math]::Abs($s.Floor - (2.41 * 0.03 + 0.02)) -lt 1e-9
}
Test-That 'previous flights that disagree past the floor are unsteady, whatever the difference' { (Get-PairLineState -Previous @(2.40, 2.70) -Tip @(2.41, 2.44) -Floor $floor).State -eq 'unsteady' }
Test-That 'and so are tip flights that do' { (Get-PairLineState -Previous @(2.40, 2.42) -Tip @(2.41, 2.70) -Floor $floor).State -eq 'unsteady' }
Test-That 'a statistic with no floor is unpaired' { (Get-PairLineState -Previous @(4.0, 4.0) -Tip @(5.5, 5.5) -Floor (Get-PairFloor $pb 'gpu' 'p99')).State -eq 'unpaired' }
$r = Test-Pair $pb (Busy 2.40) (Busy 2.41) (Busy 2.44) (Busy 2.42)
Test-That 'a run over only on a busy machine, within the floor of its previous binary, is paired, saying against what' {
  $r.Verdict -eq 'paired' -and @($r.Pair.Rows).Count -eq 1 -and $r.Pair.Rows[0].Line -eq 'gpu_ms.total' -and $r.MachineState -match "the test's previous"
}
$r = Test-Pair $pb (Busy 2.40) (Busy 2.60) (Busy 2.62) (Busy 2.42)
Test-That 'one a steady pair finds dearer is pair-over, naming the line' { $r.Verdict -eq 'pair-over' -and ($r.Pair.Rows | Where-Object { $_.State -eq 'dearer' }).Line -eq 'gpu_ms.total' }
$r = Test-Pair $pb (Busy 2.40) (Busy 2.41) (Busy 2.44) (Busy 2.75)
Test-That 'an unsteady pair stays inconclusive' { $r.Verdict -eq 'busy' -and $r.Pair.Rows[0].State -eq 'unsteady' }
$r = Test-Pair $pb (Busy 2.40) (New-Summary -total 2.41 -quiet $true) (Busy 2.44) (Busy 2.42)
Test-That 'a tip flight over on a quiet machine is over, whatever the pair: the absolute budget holds' { $r.Verdict -eq 'over' -and $null -eq $r.Pair }
$r = Test-Pair $pb (Busy 2.60) (Busy 2.30) (Busy 2.20) (Busy 2.60)
Test-That 'a line under its limit in either tip flight is under it, so the run passes with no pair read' { $r.Verdict -eq 'pass' -and $null -eq $r.Pair }
$r = Test-Pair $pb (Busy 2.0 -p99 5.6) (Busy 2.0 -p99 5.5) (Busy 2.0 -p99 5.5) (Busy 2.0 -p99 5.6)
Test-That 'a p99 over with no floor for it stays inconclusive, unpaired' { $r.Verdict -eq 'busy' -and $r.Pair.Rows[0].Stat -eq 'p99' -and $r.Pair.Rows[0].State -eq 'unpaired' }
$r = Test-Pair $pb (Busy 2.40 -session 'unlocked') (Busy 2.41) (Busy 2.44) (Busy 2.42)
Test-That 'a previous flight in another session state leaves the pair unread, saying why' { $r.Verdict -eq 'busy' -and $r.Pair.Why -match 'session' }
$held = [pscustomobject]@{ Asked = $true; Applied = $true; Held = $true; Cpu = 4; Thread = 1; Looks = 3; Why = '' }
$slipped = [pscustomobject]@{ Asked = $true; Applied = $true; Held = $false; Cpu = 4; Thread = 1; Looks = 3; Why = 'moved' }
$r = Test-Pair $pb (Busy 2.40) (Busy 2.41) (Busy 2.44) (Busy 2.42) @($slipped, $held, $held, $held)
Test-That 'a previous flight whose frame thread pin did not hold leaves the pair unread' { $r.Verdict -eq 'busy' -and $r.Pair.Why -match 'pin' }
# The frame thread's median moved with others' CPU by up to 21 % on the floor's nights, so a CPU line
# is never paired into a pass: it stays inconclusive, its difference said for whoever decides.
$cpuBudget = New-PairBudget
$cpuBudget.tolerance.pair | Add-Member -NotePropertyName cpu -NotePropertyValue ([pscustomobject]@{}) -Force
$r = Test-Pair $cpuBudget (Busy 2.0 | ForEach-Object { $_.cpu_ms.median = 0.90; $_ }) (Busy 2.0 | ForEach-Object { $_.cpu_ms.median = 0.91; $_ }) `
  (Busy 2.0 | ForEach-Object { $_.cpu_ms.median = 0.92; $_ }) (Busy 2.0 | ForEach-Object { $_.cpu_ms.median = 0.90; $_ })
Test-That 'a CPU median over in both tip flights stays inconclusive, unpaired, with the difference said' {
  $p = @($r.Pair.Rows | Where-Object { $_.Line -eq 'cpu_ms' })[0]
  $r.Verdict -eq 'busy' -and $p.State -eq 'unpaired' -and $null -eq $p.Floor -and [math]::Abs($p.Difference - 0.015) -lt 1e-9
}
# A chain of pairs has an end (tolerance.pair.chain_most, 3 in the test's budget): a previous binary
# whose run rests on fewer pairs is a reference, one whose run rests on that many is not.
$r = Test-Pair $pb (Busy 2.40) (Busy 2.41) (Busy 2.44) (Busy 2.42)
$under = Test-FrameBudgetPair -Budget $pb -Run $pb.runs[0] -TipResults @((Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.41)), (Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.44))) `
  -TipSummaries @((Busy 2.41), (Busy 2.44)) -PreviousResults @((Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.40)), (Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.42))) `
  -PreviousSummaries @((Busy 2.40), (Busy 2.42)) -Chain 2
$at = Test-FrameBudgetPair -Budget $pb -Run $pb.runs[0] -TipResults @((Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.41)), (Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.44))) `
  -TipSummaries @((Busy 2.41), (Busy 2.44)) -PreviousResults @((Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.40)), (Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (Busy 2.42))) `
  -PreviousSummaries @((Busy 2.40), (Busy 2.42)) -Chain 3
Test-That 'a pair against a run two pairs deep, under the chain''s end, completes it' { $r.Verdict -eq 'paired' -and $under.Verdict -eq 'paired' -and $under.Pair.Chain -eq 2 }
Test-That 'one against a run at the chain''s end stays inconclusive, saying the chain and that it needs a flight of its own' {
  $at.Verdict -eq 'busy' -and $at.Pair.Why -match 'rests on 3 pairs in a row' -and $at.Pair.Why -match 'chain_most 3' -and $at.Pair.Why -match 'passes by itself' -and
    @($at.Pair.Rows)[0].State -eq 'within'
}
Test-That 'a budget file with no pair floor pairs nothing: a busy over stays inconclusive' {
  (Test-Pair (New-Budget) (Busy 2.40) (Busy 2.41) (Busy 2.44) (Busy 2.42)).Verdict -eq 'busy'
}
Test-That 'a budget file whose pair floor has no chain''s end is refused' {
  $nc = New-PairBudget
  $nc.tolerance.pair = [pscustomobject]@{ gpu = $nc.tolerance.pair.gpu }
  try { Assert-FrameBudget $nc; $false } catch { $_.Exception.Message -match 'chain_most' }
}
# A drift several merges long, each binary 3 % dearer than the last: every busy pair is within the
# floor and completes its gate, and the next quiet flight of the last binary is over its budget,
# because the absolute budget never moved with the chain.
$chain = @(0..5 | ForEach-Object { 2.0 * [math]::Pow(1.03, $_) })
$pairs = @(1..5 | ForEach-Object { (Test-Pair $pb (Busy ($chain[$_ - 1] + 0.4)) (Busy ($chain[$_] + 0.4)) (Busy ($chain[$_] + 0.4)) (Busy ($chain[$_ - 1] + 0.4))).Verdict })
$quietLast = Test-FrameBudgetRun -Budget $pb -Run $pb.runs[0] -Summary (New-Summary -total $chain[5] -quiet $true)
Test-That 'a drift of five pairs each within its floor is caught by the next quiet flight, never hidden by the chain' {
  -not ($pairs | Where-Object { $_ -ne 'paired' }) -and $quietLast.Verdict -eq 'over' -and (Row $quietLast 'gpu_ms.total' 'median').Over
}
Test-That 'the report sets the pair side by side' {
  $text = (Format-FrameBudgetReport -Results @((Test-Pair $pb (Busy 2.40) (Busy 2.60) (Busy 2.62) (Busy 2.42))) -Budget $pb) -join "`n"
  $text -match '\| gpu_ms\.total \| median \| 2\.400 \| 2\.420 \| 2\.600 \| 2\.620 \| 0\.200 \| 0\.092 \| dearer \|'
}

Write-Host 'the previous gated binary (T253): kept with its hash by after-gate.ps1'
$keptDir = Join-Path ([IO.Path]::GetTempPath()) ("engine-frame-budget-kept-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $keptDir | Out-Null
try {
  $fakeExe = Join-Path $keptDir ('engine-view' + $(if ($IsWindows -or $env:OS -eq 'Windows_NT') { '.exe' } else { '' }))
  Set-Content -LiteralPath $fakeExe -Value 'not an engine'
  Test-That 'a folder with no record is no previous binary' { $k = Read-KeptBinary -Dir $keptDir; -not $k.Ok -and $k.Why -match 'no kept\.json' }
  $keptFile = Join-Path $keptDir 'kept.json'
  $rec = New-KeptRecord -Exe $fakeExe -Commit '0123456789abcdef0123' -Batch 'b99' -Budgets ([pscustomobject]@{ state = 'green'; rests_on = @('front', 'pair'); pair_chains = [pscustomobject]@{ 'scene-1080p' = 2 } })
  $rec | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $keptFile
  Test-That 'one whose record names its bytes is, and says its commit, batch and each run''s chain' {
    $k = Read-KeptBinary -Dir $keptDir
    $k.Ok -and $k.Commit -eq '0123456789abcdef0123' -and $k.PairChains['scene-1080p'] -eq 2 -and $k.Said -match '0123456789ab \(b99\)' -and $k.Said -match 'scene-1080p \(2 in a row\)'
  }
  Test-That 'a gate that recorded no chains keeps an empty map, which reads as every run at zero' {
    $e = New-KeptRecord -Exe $fakeExe -Commit 'c' -Budgets ([pscustomobject]@{ state = 'green'; rests_on = @('front') })
    $e.budgets.pair_chains.Count -eq 0
  }
  # A record missing a field, or of a binary whose budgets were not green, is no reference.
  $good = Get-Content -LiteralPath $keptFile -Raw
  $noChains = $good | ConvertFrom-Json
  $noChains.budgets.PSObject.Properties.Remove('pair_chains')
  $noChains | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $keptFile
  Test-That 'one whose record lacks its pair chains is refused, never read as a chain of zero' { $k = Read-KeptBinary -Dir $keptDir; -not $k.Ok -and $k.Why -match 'pair_chains' }
  $notGreen = $good | ConvertFrom-Json
  $notGreen.budgets.state = 'inconclusive'
  $notGreen | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $keptFile
  Test-That 'one whose budgets were not decided green is refused' { $k = Read-KeptBinary -Dir $keptDir; -not $k.Ok -and $k.Why -match "'inconclusive', not green" }
  Set-Content -LiteralPath $keptFile -Value $good
  Add-Content -LiteralPath $fakeExe -Value 'rebuilt'
  Test-That 'one whose engine-view is not the bytes its record names is refused' { $k = Read-KeptBinary -Dir $keptDir; -not $k.Ok -and $k.Why -match 'not the' }
  # T328: the occupancy column, read by the occupancy pair alone. The budgets' Ok never moves with it.
  Set-Content -LiteralPath $fakeExe -Value 'not an engine'
  $budgetsGreen = [pscustomobject]@{ state = 'green'; rests_on = @('front'); pair_chains = [pscustomobject]@{} }
  $writeKept = { param($occupancy) New-KeptRecord -Exe $fakeExe -Commit 'c0ffee' -Batch 'b98' -Budgets $budgetsGreen -Occupancy $occupancy | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $keptFile }
  & $writeKept ([ordered]@{ recorded = 'yes'; state = 'red'; entries = @() })
  $kRed = Read-KeptBinary -Dir $keptDir
  $jRed = Get-Content -LiteralPath $keptFile -Raw | ConvertFrom-Json
  & $writeKept ([pscustomobject]@{ recorded = 'yes'; state = 'inconclusive' })
  $kInc = Read-KeptBinary -Dir $keptDir
  & $writeKept $null
  $kNone = Read-KeptBinary -Dir $keptDir
  $jNone = Get-Content -LiteralPath $keptFile -Raw | ConvertFrom-Json
  $old = Get-Content -LiteralPath $keptFile -Raw | ConvertFrom-Json; $old.PSObject.Properties.Remove('occupancy'); $old | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $keptFile
  $kOld = Read-KeptBinary -Dir $keptDir
  Test-That 'the record keeps the verdict''s occupancy column, and a verdict with none says so (T328)' {
    $jRed.occupancy.recorded -eq 'yes' -and $jRed.occupancy.state -eq 'red' -and @($jRed.occupancy.PSObject.Properties).Count -eq 2 -and
      $jNone.occupancy.recorded -eq 'not in the verdict' -and $jNone.occupancy.state -eq ''
  }
  Test-That 'a binary whose gate held the occupancy column red is a reference for the budgets and not for the occupancy pair (T328)' {
    $kRed.Ok -and -not $kRed.OccupancyOk -and $kRed.OccupancyState -eq 'red' -and $kRed.OccupancyWhy -match 'occupancy column red'
  }
  Test-That 'an inconclusive column and a verdict with no column are references for both; a record from before T328 is refused by the occupancy pair alone' {
    $kInc.Ok -and $kInc.OccupancyOk -and $kInc.OccupancyState -eq 'inconclusive' -and $kNone.Ok -and $kNone.OccupancyOk -and
      $kOld.Ok -and -not $kOld.OccupancyOk -and $kOld.OccupancyWhy -match 'records no occupancy column'
  }
} finally { Remove-Item -Recurse -Force -LiteralPath $keptDir -ErrorAction SilentlyContinue }

Write-Host 'a budget file the gate refuses'
$bad = New-PairBudget
$bad.tolerance.pair.gpu.median = [pscustomobject]@{ pct = 3 }
Test-That 'a pair floor without its milliseconds' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'tolerance\.pair\.gpu\.median needs pct and ms' } }
$bad = New-Budget
$bad.runs[0].budgets.locked.baseline = [pscustomobject]@{ date = '2026-10-07'; by = 'test' }
Test-That 'a run whose baseline does not say why' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'why' } }
$bad = New-Budget
$bad.runs = @($bad.runs[0], $bad.runs[0])
Test-That 'two runs with one id' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'twice' } }
$bad = New-Budget
$bad.runs[0].budgets.locked.gpu_ms.cull = [pscustomobject]@{ median = 0.3 }
Test-That 'a line without its p99' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'p99' } }
$bad = New-Budget
$bad.runs[0] | Add-Member -NotePropertyName gpu_ms -NotePropertyValue ([pscustomobject]@{ total = [pscustomobject]@{ median = 1; p99 = 2 } })
Test-That 'a budget outside a session state (the v1 shape)' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'budgets\.<session>' } }
$bad = New-Budget
$bad.runs[0].budgets = [pscustomobject]@{ asleep = (New-Set) }
Test-That 'a session state that is not locked or unlocked' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'not a session state' } }
$bad = New-Budget
$bad.runs[0].budgets = [pscustomobject]@{}
Test-That 'a run with no budget at all' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'no budgets' } }
$bad = New-Budget
$bad.format = 'engine.frame-budgets.v1'
Test-That 'the v1 format' { try { Assert-FrameBudget $bad; $false } catch { $_.Exception.Message -match 'v1' } }

Write-Host 'the committed budget file'
$committed = Join-Path $Root 'content/budgets/frame-budgets.json'
Test-That 'reads, and every run names a scene and a path that exist' {
  $plan = Read-FrameBudget -Path $committed
  @($plan.runs).Count -gt 0 -and -not (@($plan.runs) | Where-Object { -not (Test-Path (Join-Path $Root $_.scene)) -or -not (Test-Path (Join-Path $Root $_.path)) })
}
Test-That 'and every baseline in it says which session state it was flown in' {
  $plan = Read-FrameBudget -Path $committed
  -not (@($plan.runs) | ForEach-Object { $run = $_; $run.budgets.PSObject.Properties | Where-Object { $_.Value.baseline.session -ne $_.Name } })
}

Test-That 'and holds the pair''s floor T253 measured: the GPU median only (no CPU line, no p99, which a pair cannot hold), and the chain''s end' {
  $plan = Read-FrameBudget -Path $committed
  $null -ne (Get-PairFloor $plan 'gpu' 'median') -and $null -eq (Get-PairFloor $plan 'cpu' 'median') -and
    $null -eq (Get-PairFloor $plan 'gpu' 'p99') -and $null -eq (Get-PairFloor $plan 'cpu' 'p99') -and $plan.tolerance.pair.chain_most -eq 3
}

Write-Host 'the script over summaries it did not fly'
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-frame-budget-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $scratch | Out-Null
try {
  $budgetFile = Join-Path $scratch 'budgets.json'
  (New-Budget) | ConvertTo-Json -Depth 12 | Set-Content $budgetFile
  function Write-Run([string]$dir, $summary) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    @('{"repeat":0,"frame":0}', ($summary | ConvertTo-Json -Depth 12 -Compress)) | Set-Content (Join-Path $dir 'scene-1080p.jsonl')
  }
  $within = Join-Path $scratch 'within'
  Write-Run $within (New-Summary)
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $within
  Test-That 'a run within budget exits 0 and writes its report' { $LASTEXITCODE -eq 0 -and (Test-Path (Join-Path $within 'report.md')) }
  $overDir = Join-Path $scratch 'over'
  Write-Run $overDir (New-Summary -cull 0.9)
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $overDir).Out
  Test-That 'a run over budget exits 1 and names the pass' { $LASTEXITCODE -eq 1 -and $said -match 'over: gpu_ms\.cull median' }
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $overDir -Rebaseline
  Test-That 'a re-baseline without a reason is refused and leaves the file alone' {
    $LASTEXITCODE -ne 0 -and (Read-FrameBudget -Path $budgetFile).runs[0].budgets.locked.gpu_ms.cull.median -eq 0.3
  }
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $overDir -Rebaseline -Reason 'the cull does more now' -By 'tester'
  $now = Read-FrameBudget -Path $budgetFile
  Test-That 'one with a reason writes the measured numbers and the record' {
    $LASTEXITCODE -eq 0 -and $now.runs[0].budgets.locked.gpu_ms.cull.median -eq 0.9 -and $now.runs[0].budgets.locked.baseline.by -eq 'tester' -and $now.runs[0].budgets.locked.baseline.reason -eq 'the cull does more now'
  }

  # The session state through the script (T161): the budget holds the locked set re-baselined just
  # above; an unlocked flight finds no unlocked set, says so and exits 6; a re-baseline from it takes
  # the unlocked set beside the locked one; the same flight then passes, and a locked flight is still
  # held to the locked numbers.
  $unlockedDir = Join-Path $scratch 'unlocked'
  Write-Run $unlockedDir (New-Summary -session 'unlocked' -total 0.8 -totalP99 1.5 -cull 0.04)
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $unlockedDir).Out
  Test-That 'an unlocked flight against a locked budget only exits 6 and says there is no unlocked baseline' {
    $LASTEXITCODE -eq 6 -and $said -match 'nobaseline' -and $said -match 'no unlocked baseline' -and $said -match 'INCONCLUSIVE'
  }
  $changedDir = Join-Path $scratch 'changed'
  Write-Run $changedDir (New-Summary -session 'changed')
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $changedDir -Rebaseline -Reason 'mixed' -By 'tester'
  Test-That 'a re-baseline from a flight whose session changed is refused and writes nothing' {
    $LASTEXITCODE -ne 0 -and $null -eq (Read-FrameBudget -Path $budgetFile).runs[0].budgets.PSObject.Properties['unlocked']
  }
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $unlockedDir -Rebaseline -Reason 'the state a player is in' -By 'tester'
  $now = Read-FrameBudget -Path $budgetFile
  Test-That 'a re-baseline unlocked stores the unlocked set beside the locked one' {
    $LASTEXITCODE -eq 0 -and $now.runs[0].budgets.unlocked.gpu_ms.total.median -eq 0.8 -and $now.runs[0].budgets.unlocked.baseline.session -eq 'unlocked' -and
    $now.runs[0].budgets.locked.gpu_ms.cull.median -eq 0.9
  }
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $unlockedDir
  Test-That 'after which the unlocked flight passes' { $LASTEXITCODE -eq 0 }
  $lockedSlow = Join-Path $scratch 'locked-slow'
  Write-Run $lockedSlow (New-Summary -session 'locked' -cull 1.5)
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $lockedSlow).Out
  Test-That 'and a locked flight is still held to the locked numbers' { $LASTEXITCODE -eq 1 -and $said -match 'over: gpu_ms\.cull median' -and $said -match 'the locked baseline' }

  # The frame thread's modes through the script (T221), with the records beside the summary as
  # engine-view writes them, re-read from where they are kept into a report directory of its own.
  # The budget file's locked cpu_ms median is still the test's 0.5 (limit 0.725).
  function Write-Records([string]$dir, [double[]]$frames) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $lines = for ($i = 0; $i -lt $frames.Count; $i++) { '{"frame":' + $i + ',"cpu":{"passes":0.01},"cpu_ms":' + $frames[$i].ToString('R', [Globalization.CultureInfo]::InvariantCulture) + ',"repeat":0}' }
    @($lines) + @((New-Summary -cpu (Get-WholeMedian $frames)) | ConvertTo-Json -Depth 12 -Compress) | Set-Content (Join-Path $dir 'scene-1080p.jsonl')
  }
  $kept = Join-Path $scratch 'kept-slow'
  Write-Records $kept (New-Frames 0.5 0.53)
  Test-That 'Read-FrameCpu reads every frame record and leaves the summary out' { (Read-FrameCpu -Path (Join-Path $kept 'scene-1080p.jsonl')).Count -eq 2000 }
  $reportDir = Join-Path $scratch 'kept-slow-report'
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $kept -Out $reportDir).Out
  Test-That 'a kept flight whose whole median sits in the slow mode is over by it, says the share, and is reported elsewhere' {
    $LASTEXITCODE -eq 1 -and $said -match 'over: cpu_ms median' -and $said -match 'slow share 5[23]\.\d%' -and
    (Test-Path (Join-Path $reportDir 'report.md')) -and -not (Test-Path (Join-Path $kept 'report.md'))
  }
  Test-That 'and report.json carries the modes as numbers' {
    $j = Get-Content (Join-Path $reportDir 'report.json') -Raw | ConvertFrom-Json
    $mo = @($j)[0].Modes; $mo.SlowShare -is [double] -and $mo.FastMedian -is [double] -and $mo.WholeMedian -gt 0.725
  }
  $calm = Join-Path $scratch 'kept-calm'
  Write-Records $calm (New-Frames 0.5 0.0)
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $calm -Out (Join-Path $scratch 'kept-calm-report')).Out
  Test-That 'one with no slow frame passes and says a share of none' { $LASTEXITCODE -eq 0 -and $said -match 'slow share 0\.0%' }

  # The common rise through the script (T230). One flight kept twice, its records with their passes and
  # without: ten frames of 200 up by 1.1 ms in each of three passes, so `total` is 5.3 on them, its p99
  # (197.01 of the sorted frames) is 5.3 against the locked limit of 4.0 x 1.2 + 0.1 = 4.9, and 2.0
  # without them.
  $passFile = Join-Path $scratch 'passes.jsonl'
  @('{"repeat":1,"frame":7,"gpu_ms":{"cull":0.25,"hw":null}}', '{"repeat":0,"frame":8,"gpu_ms":null}', '{"repeat":0,"frame":9}',
    '{"format":"engine.flythrough.v1","frames":3,"gpu_ms":{"cull":{"median":0.25}}}') | Set-Content $passFile
  $read = Read-FramePasses -Path $passFile
  Test-That 'Read-FramePasses reads each record''s passes with a null as one and leaves the summary out' {
    $read.Count -eq 3 -and $read[0].Repeat -eq 1 -and $read[0].Frame -eq 7 -and $read[0].Passes['cull'] -eq 0.25 -and
      $read[0].Passes.ContainsKey('hw') -and $null -eq $read[0].Passes['hw'] -and $null -eq $read[1].Passes -and $null -eq $read[2].Passes
  }
  function Write-PassRecords([string]$dir, [object[]]$frames, [bool]$passes) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $lines = foreach ($f in $frames) {
      $record = [ordered]@{ repeat = $f.Repeat; frame = $f.Frame; cpu_ms = 0.5 }
      if ($passes) { $record['gpu_ms'] = $f.Passes }
      $record | ConvertTo-Json -Depth 4 -Compress
    }
    @($lines) + @((New-Summary -totalP99 5.3) | ConvertTo-Json -Depth 12 -Compress) | Set-Content (Join-Path $dir 'scene-1080p.jsonl')
  }
  $held = New-PassFrames 200 { param($i, $p) if ($i -ge 60 -and $i -lt 70) { Add-Rise $p 1.1 } }
  Write-PassRecords (Join-Path $scratch 'rise') $held $true
  Write-PassRecords (Join-Path $scratch 'rise-bare') $held $false
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries (Join-Path $scratch 'rise')).Out
  $riseCode = $LASTEXITCODE
  Test-That 'an over whose p99 is a common rise''s stays over with exit 1 and says both' {
    $riseCode -eq 1 -and $said -match 'over: gpu_ms\.total p99 5\.300' -and $said -match 'common rise \(recorded, decides nothing\): 10 of 200 frames' -and
      $said -match 'gpu_ms\.total p99 5\.300 ms would be 2\.000 with those frames left out, limit 4\.900'
  }
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries (Join-Path $scratch 'rise-bare')).Out
  $bareCode = $LASTEXITCODE
  Test-That 'records with no passes say the reading is absent' { $said -match 'common rise \(recorded, decides nothing\): absent: no frame record carries' }
  # The keys a single flight's result had before the block, then the block; and the file's own text up
  # to it, which what the records say of a rise must not move.
  $withText = Get-Content (Join-Path $scratch 'rise/report.json') -Raw
  $bareText = Get-Content (Join-Path $scratch 'rise-bare/report.json') -Raw
  Test-That 'report.json gains the block as its last key after the keys it had' {
    $with = @($withText | ConvertFrom-Json)[0]
    $bare = @($bareText | ConvertFrom-Json)[0]
    $keys = 'Id Verdict Device Session Compared Quiet Rows Missing MachineState Modes GpuShare Pin BoardPower CommonRise'
    (@($with.PSObject.Properties.Name) -join ' ') -ceq $keys -and (@($bare.PSObject.Properties.Name) -join ' ') -ceq $keys -and
      $with.CommonRise.Common -eq 10 -and $with.CommonRise.OnePassUpBy.resolve.Frames -eq 0 -and $null -eq $bare.CommonRise.Common -and -not $with.CommonRise.Decides
  }
  Test-That 'and its text before the block is the same whatever the block says' {
    $at = $withText.IndexOf('"CommonRise"', [StringComparison]::Ordinal)
    $riseCode -eq $bareCode -and $at -gt 0 -and $at -eq $bareText.IndexOf('"CommonRise"', [StringComparison]::Ordinal) -and
      $withText.Substring(0, $at) -ceq $bareText.Substring(0, $at)
  }

  # A record the reader throws on: `frame` is a number and no whole one, so GetInt64 throws out of
  # Read-FramePasses into frame-budget.ps1's catch. The flight is within its budget and stays so.
  $odd = Join-Path $scratch 'rise-odd'
  New-Item -ItemType Directory -Force -Path $odd | Out-Null
  @('{"repeat":0,"frame":7.5,"gpu_ms":{"cull":0.3}}', ((New-Summary) | ConvertTo-Json -Depth 12 -Compress)) | Set-Content (Join-Path $odd 'scene-1080p.jsonl')
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $odd).Out
  $oddCode = $LASTEXITCODE
  Test-That 'records the reading fails on leave the verdict and say why there is none' {
    $j = @(Get-Content (Join-Path $odd 'report.json') -Raw | ConvertFrom-Json)[0]
    $oddCode -eq 0 -and $j.Verdict -eq 'pass' -and $j.CommonRise.Why -match '^the records could not be read: ' -and $null -eq $j.CommonRise.Common -and
      $said -match 'common rise \(recorded, decides nothing\): absent: the records could not be read'
  }

  # A pair through the script (T253): a kept pair's four records re-read where they are, against a
  # budget file with the test's floor (the locked total re-baselined above is 2.0, limit 2.25).
  $pairBudget = Join-Path $scratch 'pair-budgets.json'
  $pp = Read-FrameBudget -Path $budgetFile
  $pp.tolerance | Add-Member -NotePropertyName pair -NotePropertyValue ([pscustomobject]@{ gpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 3; ms = 0.02 } }; chain_most = 3 })
  $pp | ConvertTo-Json -Depth 12 | Set-Content $pairBudget
  function Write-Pair([string]$dir, [double[]]$totals) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $i = 0
    foreach ($f in (Get-PairOrder)) {
      $s = New-Summary -total $totals[$i] -cull 0.9 -quiet $false
      @('{"repeat":0,"frame":0}', ($s | ConvertTo-Json -Depth 12 -Compress)) | Set-Content (Get-PairJsonl $dir 'scene-1080p' $f.Side $f.N)
      $i++
    }
    # The previous binary's warm-up flight, kept beside the four and never read as a side: a cold
    # one, far slower, which would make any pair it entered unsteady.
    $w = Get-PairFlights | Where-Object { -not $_.Judged }
    @('{"repeat":0,"frame":0}', ((New-Summary -total 9.99 -cull 0.9 -quiet $false) | ConvertTo-Json -Depth 12 -Compress)) | Set-Content (Get-PairJsonl $dir 'scene-1080p' $w.Side $w.N)
  }
  $pairWithin = Join-Path $scratch 'pair-within'
  Write-Pair $pairWithin @(2.40, 2.41, 2.44, 2.42)
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $pairBudget -FromSummaries $pairWithin -Out (Join-Path $scratch 'pair-within-report')).Out
  Test-That 'a kept pair within its floor is re-read as paired, exit 0, with its rows side by side' {
    $LASTEXITCODE -eq 0 -and $said -match 'scene-1080p: paired' -and $said -match 'pair: gpu_ms\.total median previous 2\.400, 2\.420; tip 2\.410, 2\.440' -and
    (Get-Content (Join-Path $scratch 'pair-within-report/report.md') -Raw) -match '\| within \|'
  }
  $pairDearer = Join-Path $scratch 'pair-dearer'
  Write-Pair $pairDearer @(2.40, 2.60, 2.62, 2.42)
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $pairBudget -FromSummaries $pairDearer -Out (Join-Path $scratch 'pair-dearer-report')).Out
  Test-That 'and one a steady pair finds dearer exits 1, saying so' { $LASTEXITCODE -eq 1 -and $said -match 'scene-1080p: pair-over' -and $said -match ': dearer' }
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $pairBudget -Exe (Join-Path $scratch 'pair-budgets.json') -Previous $scratch -Rebaseline -Reason 'x' -AnyDevice).Out
  Test-That 'a pair never re-baselines' { $LASTEXITCODE -ne 0 -and $said -match 'never sets a budget' }

  # The measurement rule through the scripts (ADR-0064). The budget file is the re-baselined one.
  $recon = Join-Path $scratch 'reconstructed'
  Write-Run $recon (Move-Times (Add-Block (New-Summary -total 0.1 -cull 0.01) -provider 'engine'))
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $recon).Out
  Test-That 'frame-budget.ps1 refuses a reconstructed summary with exit 5 and says why' { $LASTEXITCODE -eq 5 -and $said -match 'refused: reconstructed \(engine' -and $said -match 'REFUSED' }
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $recon -Rebaseline -Reason 'it looked fast' -By 'tester'
  Test-That 'and never re-baselines from it' { $LASTEXITCODE -ne 0 -and (Read-FrameBudget -Path $budgetFile).runs[0].budgets.locked.gpu_ms.cull.median -eq 0.9 }

  # tools/flythrough.ps1 over a stand-in for engine-view that prints one summary line: the matrix
  # puts a native run's numbers in its table and refuses a reconstructed one.
  $stub = Join-Path $scratch 'view-stub.ps1'
  $line = { param($s) $s | Add-Member -NotePropertyName views -NotePropertyValue 'single' -PassThru | ConvertTo-Json -Depth 12 -Compress }
  $nativeLine = & $line (Add-Block (New-Summary))
  $reconLine = & $line (Move-Times (Add-Block (New-Summary) -provider 'engine'))
  @("if (`$env:ENGINE_TEST_STUB_RECONSTRUCTED -eq '1') { @'", $reconLine, "'@ } else { @'", $nativeLine, "'@ }", 'exit 0') | Set-Content $stub
  $fly = Join-Path $PSScriptRoot 'flythrough.ps1'
  $flyArgs = @('-Exe', $stub, '-Resolutions', '640x360', '-Occlusion', 'on', '-WaitQuiet', '0')
  $env:ENGINE_TEST_STUB_RECONSTRUCTED = '0'
  # Hermetic: no real nvidia-smi beside these stand-in flights (the sampler is flythrough.ps1's
  # default; tools/board-power.Tests.ps1 tests it with a stand-in of its own).
  # And a lock of the test's own: flythrough.ps1 takes the GPU lock itself (T523).
  $savedPower = $env:ENGINE_BOARD_POWER
  $savedFlyLock = $env:ENGINE_GPU_LOCK
  $env:ENGINE_BOARD_POWER = '0'
  $env:ENGINE_GPU_LOCK = Join-Path $scratch 'fly-gpu.lock'
  $nativeOut = Join-Path $scratch 'fly-native'
  $null = Invoke-TestScript $fly @flyArgs -Out $nativeOut
  Test-That 'flythrough.ps1 tabulates a native run' { $LASTEXITCODE -eq 0 -and (Get-Content (Join-Path $nativeOut 'summary.md') -Raw) -match '\| 2\.000 \|' }
  Test-That 'and starts no sampler beside a stand-in' { @(Get-Content (Join-Path $nativeOut 'summary.json') -Raw | ConvertFrom-Json)[0].board_power.absent -match 'ENGINE_BOARD_POWER=0' }
  $env:ENGINE_TEST_STUB_RECONSTRUCTED = '1'
  $reconOut = Join-Path $scratch 'fly-reconstructed'
  $null = Invoke-TestScript $fly @flyArgs -Out $reconOut
  $table = Get-Content (Join-Path $reconOut 'summary.md') -Raw
  Test-That 'flythrough.ps1 refuses a reconstructed run: exit 1, a row that says refused, and no number of it' { $LASTEXITCODE -eq 1 -and $table -match 'refused: reconstructed \(engine' -and $table -notmatch '\| 2\.000 \|' }
  Remove-Item Env:ENGINE_TEST_STUB_RECONSTRUCTED -ErrorAction SilentlyContinue
  $env:ENGINE_BOARD_POWER = $savedPower
  $env:ENGINE_GPU_LOCK = $savedFlyLock
  Test-That 'no child was lost after the last check above' { $true }
} finally {
  Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
