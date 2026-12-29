<#
.SYNOPSIS
  The flythrough measurement matrix: one scene and one camera path, flown at every resolution
  asked for with occlusion culling on and off (docs/plan/09-testing-profiling.md §9.4,
  docs/experiments/flythrough-desert-overlook.md).

.DESCRIPTION
  tools/flythrough.ps1 [-Preset msvc-release] [-Set substitute|overlay]
                       [-Resolutions 1920x1080,2560x1440,3840x2160,11520x2160]
                       [-Occlusion on,off] [-Raster hw] [-Shadows off|rt|csm|auto] [-Repeat 3] [-Warmup 240]
                       [-Frames 0] [-PageBudgetPct 0] [-Census] [-Verify] [-Markers]
                       [-Out <dir>] [-Overlay <manifest>] [-WaitQuiet 600] [-RequireQuiet]
                       [-LockTimeoutMinutes 240]
                       [-Exe <engine-view>] [-Scene <scene.json>] [-CameraPath <path.json>]

  Runs `engine-view --benchmark` once per (resolution, occlusion) pair and keeps each run's
  per-frame `.jsonl` in -Out, then writes `summary.json` (every run's summary line) and
  `summary.md` (one table: the frame's median, p95 and p99 from the GPU timers, the passes'
  medians, the visible pairs, the wall time, and the machine state each run recorded). A width of
  11520 is drawn as a three-monitor surround (`--views surround3`), which is what that resolution
  is on the machine it describes (plan 04 §4.1, experiment E9).

  -Set overlay adds `--overlay` with the owner's landmark manifest (-Overlay, default
  scenes/desert-overlook/landmarks.json in the local folder, tools/lib/LocalRoot.psm1); the scene falls back to
  its committed substitutes for anything the manifest does not name, and every run's summary says
  which mesh came from where.

  -Markers instead reads the path's marker frames the way the scene's README reports them: a
  `--census-pixels` run at 640x360 with occlusion culling on and one with it off, and one line per
  marker with each landmark's pixels and its visible pairs on/off.

  **Start it by itself, not inside `tools/gpu-lock.ps1 run`** (roadmap T523;
  docs/subsystems/gpu_lock.md, "A flight waits for quiet before it asks for the lock"):

    tools/flythrough.ps1 -Set substitute

  Each run of the matrix waits for a quiet machine with no lock held, then takes the machine-wide GPU
  lock, looks once more and flies; when the machine is no longer quiet with the lock in hand it gives
  the lock back and waits again, inside the same limit. So the card is kept for the flight and not
  for the wait, and others get it between two runs. engine-view finds the lock held on its behalf, so
  its own machine-state check sees it as its own (docs/subsystems/bench.md, "The GPU lock").
  -WaitQuiet (seconds, default 600) is that limit for each run, and at its end the run flies either
  way; with -RequireQuiet it is not flown, and one engine-view itself finds busy after its load (exit
  4) gives the lock back and waits again while the limit lasts. -WaitQuiet 0 is no wait and no look:
  the lock, then the flight. -LockTimeoutMinutes bounds a run's time in the lock's line; a run that
  does not get the lock ends the matrix there, with what flew before it written.

  Under a lock its caller holds (`gpu-lock.ps1 run`) it refuses to start with exit 2, because the wait
  would be made inside that hold; with -WaitQuiet 0 there is no wait and it flies under the caller's
  hold. -Markers measures no time, so it takes the lock round each of its two runs and never waits
  for quiet.

  Every run's entry in summary.json says what its turn cost as `lock_turn`: `waited_quiet_s` with no
  lock held, `waited_lock_s` in the line, `held_s`, how often the lock was given back, and the last
  look. summary.md lists the same under the table.

  Every row is a native measurement (ADR-0064): the matrix passes no flag that turns sampling over
  time on, and a run whose summary says otherwise (a `reconstruction` block with a provider or an
  internal size below the output's, or times under `reconstructed`) gets a row that says
  "refused" in place of its numbers and fails the script.

  Every run has the card's watts beside it (T257; docs/subsystems/bench.md, "The card's watts
  beside a flight"): nvidia-smi sampled every 250 ms into `<tag>.power.csv` in -Out while the run
  flies, reduced over the summary's measured windows only, and written into summary.json as
  `board_power` and into the table; absent with a reason where nothing could be read. On by default
  here (ENGINE_BOARD_POWER=0 turns it off); tools/frame-budget.ps1 samples only with =1 (T259).
  With ENGINE_BOARD_LINK=1 a second sampler reads the PCIe link once a second into `<tag>.link.txt`,
  and the summary carries it as `board_link` (R227; the same section of bench.md). It ends by its
  own count, so each run then waits for its last round, about five seconds. ENGINE_BOARD_POWER=0
  turns both off.

  Exit code: 0 when every run succeeded, 2 when it refused to start under its caller's GPU lock,
  1 otherwise.
#>
[CmdletBinding()]
param(
  [string]$Preset = 'msvc-release',
  [ValidateSet('substitute', 'overlay')] [string]$Set = 'substitute',
  [string[]]$Resolutions = @('1920x1080', '2560x1440', '3840x2160', '11520x2160'),
  [string[]]$Occlusion = @('on', 'off'),
  [string]$Raster = 'hw',
  [string]$Shadows = 'off',
  [int]$Repeat = 3,
  [int]$Warmup = 240,
  [int]$Frames = 0,
  [int]$PageBudgetPct = 0,
  [switch]$Census,
  [switch]$Verify,
  [switch]$Markers,
  [string]$Out = '',
  [string]$Overlay = '',
  [int]$WaitQuiet = 600,
  [switch]$RequireQuiet,
  [double]$LockTimeoutMinutes = 240,
  [string]$Exe = '',
  [string]$Scene = '',
  [string]$CameraPath = '',
  [string[]]$Extra = @()
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
# The measurement rule's one implementation (ADR-0064): Get-ReconstructionRefusal.
Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
# The card's watts beside each run, over its measured frames only (T257; bench.md, "The card's
# watts beside a flight").
Import-Module (Join-Path $PSScriptRoot 'lib/BoardPower.psm1') -Force
# The wait for a quiet machine and the GPU lock, in that order (T523).
Import-Module (Join-Path $PSScriptRoot 'lib/FlightTurn.psm1') -Force
# Before anything is made or started: a wait inside the caller's hold is the fault T523 closed, and a
# matrix that found out at its first run would have queued for the card to say so.
if ($WaitQuiet -gt 0 -and -not $Markers) {
  $refusal = Get-FlightTurnRefusal
  if ($refusal) {
    [Console]::Error.WriteLine("flythrough: $refusal")
    exit 2
  }
}
if (-not $Exe) {
  $Exe = Join-Path $Root ("build/$Preset/bin/engine-view" + $(if ($IsWin) { '.exe' } else { '' }))
}
if (-not (Test-Path $Exe)) { throw "flythrough: no engine-view at $Exe; build the preset first" }
if (-not $Scene) { $Scene = Join-Path $Root 'content/test-scenes/desert-overlook/scene.json' }
if (-not $CameraPath) { $CameraPath = Join-Path $Root 'content/test-scenes/desert-overlook/camera-path.json' }
if (-not $Out) {
  $Out = Join-Path $Root ("build/$Preset/flythrough/" + (Get-Date -Format 'yyyyMMdd-HHmmss') + "-$Set")
}
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$common = @('--scene', $Scene, '--camera-path', $CameraPath, '--raster', $Raster)
# engine-view takes off, rt or csm; auto is what no flag means (rt where the device can trace, the
# cascaded shadow maps where it cannot).
if ($Shadows -ne 'auto') { $common += @('--shadows', $Shadows) }
if ($Set -eq 'overlay') {
  # The owner's manifest lives in the local folder (tools/lib/LocalRoot.psm1), spelt with forward
  # slashes as engine-view's summary has always recorded it.
  if (-not $Overlay) {
    Import-Module (Join-Path $PSScriptRoot 'lib/LocalRoot.psm1') -Force
    $Overlay = (Join-Path (Get-EngineLocalRoot) 'scenes/desert-overlook/landmarks.json') -replace '\\', '/'
  }
  if (-not (Test-Path $Overlay)) { throw "flythrough: no overlay manifest at $Overlay" }
  $common += @('--overlay', $Overlay)
}
if ($PageBudgetPct -gt 0) { $common += @('--page-budget-pct', "$PageBudgetPct") }
$common += $Extra

# One engine-view run; the last line of its stdout is the summary.
function Invoke-View([string[]]$Arguments) {
  $output = & $Exe @Arguments 2>&1
  $code = $LASTEXITCODE
  $lines = @($output | ForEach-Object { "$_" })
  $summary = $null
  for ($i = $lines.Count - 1; $i -ge 0; $i--) {
    if ($lines[$i].StartsWith('{')) { $summary = $lines[$i] | ConvertFrom-Json; break }
  }
  $warnings = @($lines | Where-Object { $_ -like 'WARNING:*' })
  return [pscustomobject]@{ Code = $code; Summary = $summary; Warnings = $warnings; Output = $lines }
}

function Format-Ms([double]$v) { '{0:N3}' -f $v }

# The worst "others" CPU and GPU utilization either machine-state sample saw: what a reader needs
# beside every row to know whether it is a cost or an upper bound.
function Get-State($summary) {
  $ms = $summary.machine_state
  if ($null -eq $ms) { return 'not recorded' }
  $cpu = @($ms.start.cpu_others_pct, $ms.end.cpu_others_pct) | Where-Object { $null -ne $_ } | Measure-Object -Maximum
  $gpu = @($ms.start.gpu_util_pct) | Where-Object { $null -ne $_ } | Measure-Object -Maximum
  $quiet = if ($summary.quiet) { 'quiet' } else { 'WARNING' }
  return '{0}: others {1:N1}% CPU, GPU {2}% before' -f $quiet, $cpu.Maximum, $gpu.Maximum
}

if ($Markers) {
  $names = @('skyscraper', 'office-tower', 'cathedral', 'mosque', 'wreck', 'palms')
  $runs = @{}
  foreach ($o in @('on', 'off')) {
    $jsonl = Join-Path $Out "markers-$o.jsonl"
    $argv = $common + @('--benchmark', $jsonl, '--repeat', '1', '--warmup', '30', '--census-pixels',
                        '--width', '640', '--height', '360')
    if ($o -eq 'off') { $argv += '--no-occlusion' }
    $turn = New-FlightTurn -Purpose "flythrough: markers, occlusion $o" -WaitQuiet 0 -LockTimeoutMinutes $LockTimeoutMinutes
    try {
      if (-not (Enter-FlightTurn $turn)) { throw "flythrough: the $o census was not flown: $($turn.Why)" }
      $r = Invoke-View $argv
    } finally { Exit-FlightTurn $turn }
    if ($r.Code -ne 0) { $r.Output | Select-Object -Last 5; throw "flythrough: the $o census failed ($($r.Code))" }
    # Not $frames: PowerShell names are case-insensitive, and that one is the [int] -Frames parameter.
    $byFrame = @{}
    foreach ($l in Get-Content $jsonl) {
      $j = $l | ConvertFrom-Json
      if ($null -eq $j.format) { $byFrame[[int]$j.frame] = $j }
    }
    $runs[$o] = $byFrame
  }
  $path = Get-Content $CameraPath -Raw | ConvertFrom-Json
  foreach ($m in $path.markers) {
    $on = $runs['on'][[int]$m.frame]
    $off = $runs['off'][[int]$m.frame]
    $cells = for ($k = 0; $k -lt $names.Count; $k++) {
      $px = [int]$on.pixels[$k]; $a = [int]$on.meshes[$k]; $b = [int]$off.meshes[$k]
      $state = if ($b -eq 0) { 'out of frame' } elseif ($px -eq 0) { 'hidden' } else { "$px px" }
      '{0} {1} ({2}/{3})' -f $names[$k], $state, $a, $b
    }
    '{0,5} {1,-16} pairs {2}/{3} | {4}' -f $m.frame, $m.name, $on.visible_pairs, $off.visible_pairs, ($cells -join '; ')
  }
  Write-Host "results: $Out"
  exit 0
}

$results = @()
$failed = 0
# A list given on a `pwsh -File` command line arrives as one string, so commas split it here as well
# as in PowerShell.
$Resolutions = @($Resolutions | ForEach-Object { $_ -split "," } | Where-Object { $_ })
$Occlusion = @($Occlusion | ForEach-Object { $_ -split "," } | Where-Object { $_ })
foreach ($o in $Occlusion) { if ($o -notin @("on", "off")) { throw "flythrough: -Occlusion takes on and off, not '$o'" } }
:matrix foreach ($res in $Resolutions) {
  if ($res -notmatch '^(\d+)x(\d+)$') { throw "flythrough: '$res' is not WIDTHxHEIGHT" }
  $w = [int]$Matches[1]; $h = [int]$Matches[2]
  foreach ($o in $Occlusion) {
    $tag = "$Set-$res-occlusion-$o"
    $jsonl = Join-Path $Out "$tag.jsonl"
    $argv = $common + @('--benchmark', $jsonl, '--repeat', "$Repeat", '--warmup', "$Warmup",
                        '--width', "$w", '--height', "$h")
    if ($w -eq 11520) { $argv += @('--views', 'surround3') }
    if ($o -eq 'off') { $argv += '--no-occlusion' }
    if ($Frames -gt 0) { $argv += @('--frames', "$Frames") }
    if ($Census) { $argv += '--census' }
    if ($Verify) { $argv += '--verify-occlusion' }
    # The wait for quiet is the turn's below, with no lock held, and never -WaitQuiet's seconds here:
    # engine-view would make it with the lock held for it. What engine-view gets is one look more,
    # five seconds after a busy one: its load's own uploads and builds can still stand in the card's
    # utilization when it looks, and they are nobody else's.
    if ($WaitQuiet -gt 0) { $argv += @('--wait-quiet', '5') }
    if ($RequireQuiet) { $argv += '--require-quiet' }
    Write-Host "== $tag" -ForegroundColor Cyan
    $turn = New-FlightTurn -Purpose "flythrough: $tag" -WaitQuiet $WaitQuiet -RequireQuiet:$RequireQuiet -LockTimeoutMinutes $LockTimeoutMinutes
    do {
      $r = $null
      # The sampler is this script's child for exactly the run: stopped on every way out of it, and
      # before the lock goes back, so that no query of it sits beside the next holder's work.
      $sampler = $null
      $linkSampler = $null  # the link's (R227), started only with ENGINE_BOARD_LINK=1
      try {
        if (-not (Enter-FlightTurn $turn)) { break }
        $sampler = Start-BoardPowerSampler -Path (Join-Path $Out "$tag.power.csv")
        $linkSampler = Start-BoardLinkSampler -Path (Join-Path $Out "$tag.link.txt")
        $r = Invoke-View $argv
      } finally {
        try { Stop-BoardPowerSampler $sampler; Stop-BoardPowerSampler $linkSampler } finally { Exit-FlightTurn $turn }
      }
    } while ($RequireQuiet -and $r.Code -eq 4 -and (Request-FlightTurnAgain $turn))
    $turnRecord = Get-FlightTurnRecord $turn
    Write-Host "   $(Format-FlightTurn $turnRecord)"
    if ($null -eq $r) {
      $failed++
      Write-Warning "flythrough: $tag was not flown: $($turn.Why)"
      # Without the lock there is no next run to try: the same holder is in front of it.
      if ($turn.LockRefused) {
        Write-Warning 'flythrough: the matrix stops here, for want of the GPU lock'
        break matrix
      }
      continue
    }
    if ($r.Code -ne 0 -or $null -eq $r.Summary) {
      $failed++
      Write-Warning "flythrough: $tag exited $($r.Code)"
      $r.Output | Select-Object -Last 5 | ForEach-Object { Write-Warning $_ }
      continue
    }
    $r.Warnings | ForEach-Object { Write-Host $_ -ForegroundColor Yellow }
    # What the turn waited and held, in the flight's own record (summary.json's `lock_turn`).
    $r.Summary | Add-Member -NotePropertyName lock_turn -NotePropertyValue ([pscustomobject]$turnRecord) -Force
    # The watts go into the run's summary beside its milliseconds (summary.json's `board_power`).
    $power = Get-BoardPower -Sampler $sampler -Summary $r.Summary
    $r.Summary | Add-Member -NotePropertyName board_power -NotePropertyValue $power -Force
    Write-Host "   board power over the measured frames: $(Format-BoardPower $power)"
    if ($null -ne $linkSampler) {
      $link = Get-BoardLink -Sampler $linkSampler -Summary $r.Summary
      $r.Summary | Add-Member -NotePropertyName board_link -NotePropertyValue $link -Force
      Write-Host "   the link over the measured frames: $(Format-BoardLink $link)"
    }
    $results += [pscustomobject]@{ Tag = $tag; Resolution = $res; Occlusion = $o; Summary = $r.Summary; Warnings = $r.Warnings }
  }
}

$results | ForEach-Object { $_.Summary } | ConvertTo-Json -Depth 12 | Set-Content (Join-Path $Out 'summary.json')
$md = @(
  "# Flythrough: $Set, raster $Raster, shadows $Shadows",
  '',
  "engine-view $Exe; scene $Scene; path $CameraPath. Milliseconds are GPU time from gfx::GpuTimer, per frame: each frame's median over the repeats, then the median, p95 and p99 over the path. Board watts are nvidia-smi's power.draw sampled every 250 ms over the measured frames only (the summary's measured windows; docs/subsystems/bench.md, The card's watts beside a flight).",
  '',
  '| resolution | views | occlusion | raster | shadows | frames x repeats | frame median | p95 | p99 | cull | raster pass | hiz | resolve | rt chain | shadow maps | visible pairs (median) | shadow pairs (median) | wall ms/frame | board W median (p10-p90), GPU util, samples | deterministic | machine state |',
  '|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|'
)
foreach ($r in $results) {
  $s = $r.Summary
  # The measurement rule (ADR-0064): a run that was not a native measurement has no cost to put in
  # the table. Its row says so, and the script fails: the matrix never turns reconstruction on, so
  # one that was is a flag in -Extra that does not belong in a measurement.
  $refusal = Get-ReconstructionRefusal -Summary $s
  if ($refusal) {
    $failed++
    Write-Warning "flythrough: $($r.Tag) refused: $refusal"
    $md += '| {0} | {1} | {2} | {3} | {4} | {5} x {6} | refused: {7} ||||||||||||||' -f $r.Resolution, $s.views, $r.Occlusion, $s.raster, $s.shadows, $s.frames, $s.repeats, $refusal
    continue
  }
  $raster = [double]$s.gpu_ms.hw.median + [double]$s.gpu_ms.sw.median
  # The shadow maps' column is every pass that draws them; an older engine-view's summary has none.
  $shadow = if ($null -ne $s.gpu_ms.shadow) { Format-Ms $s.gpu_ms.shadow.median } else { '-' }
  $shadowPairs = if ($null -ne $s.shadow_pairs) { '{0:N0}' -f [double]$s.shadow_pairs.median } else { '-' }
  $md += '| {0} | {1} | {2} | {3} | {4} | {5} x {6} | {7} | {8} | {9} | {10} | {11} | {12} | {13} | {14} | {15} | {16:N0} | {17} | {18:N3} | {19} | {20} | {21} |' -f `
    $r.Resolution, $s.views, $r.Occlusion, $s.raster, $s.shadows, $s.frames, $s.repeats,
    (Format-Ms $s.gpu_ms.total.median), (Format-Ms $s.gpu_ms.total.p95), (Format-Ms $s.gpu_ms.total.p99),
    (Format-Ms $s.gpu_ms.cull.median), (Format-Ms $raster), (Format-Ms $s.gpu_ms.hiz.median),
    (Format-Ms $s.gpu_ms.resolve.median), (Format-Ms $s.gpu_ms.rt.median), $shadow,
    $s.visible_pairs.median, $shadowPairs, $s.wall_ms_per_frame, (Format-BoardPower $s.board_power), $s.deterministic, (Get-State $s)
}
if ($results.Count -gt 0) {
  $first = $results[0].Summary
  $md += ''
  $md += 'Each run''s turn on the GPU (docs/subsystems/gpu_lock.md, "A flight waits for quiet before it asks for the lock"):'
  $md += ''
  foreach ($r in $results) { $md += "- $($r.Resolution), occlusion $($r.Occlusion): $(Format-FlightTurn $r.Summary.lock_turn)" }
  $md += ''
  $md += "Scene ``$($first.scene)`` $($first.scene_hash), path ``$($first.path)`` $($first.path_hash), identity $($first.identity); $($first.instances) instances, $($first.pairs) pairs, $($first.clusters) clusters."
  $md += ''
  $md += '| mesh | source | hash | clusters | triangles |'
  $md += '|---|---|---|---|---|'
  foreach ($m in $first.meshes) { $md += "| $($m.name) | $($m.source) | $($m.hash) | $($m.clusters) | $($m.triangles) |" }
}
$md -join "`n" | Set-Content (Join-Path $Out 'summary.md')
Get-Content (Join-Path $Out 'summary.md')
Write-Host "results: $Out"
exit $(if ($failed -gt 0) { 1 } else { 0 })
