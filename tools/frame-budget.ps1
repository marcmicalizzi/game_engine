#!/usr/bin/env pwsh
<#
.SYNOPSIS
  The frame-budget gate (ADR-0018): flies the budget file's path scenes, compares each run's GPU
  milliseconds per pass with its budget, and fails naming the pass that went over.

.DESCRIPTION
  tools/frame-budget.ps1 [-Preset msvc-release] [-Budget content/budgets/frame-budgets.json]
                         [-Run <id>,...] [-WaitQuiet 600] [-Out <dir>] [-Exe <engine-view>]
                         [-FromSummaries <dir>] [-AnyDevice] [-FrameCpu auto|free|<n>] [-GpuShare]
                         [-Rebaseline -Reason "<why>" [-By <who>] [-AllowBusy]]
                         [-Previous <kept binaries> [-Ddc <root>]]

  -Previous <dir> flies every run as a pair (T253; docs/subsystems/bench.md, "A busy flight judged
  by a pair"): the engine-view tools/after-gate.ps1 -CopyTo kept in <dir> (checked against the hash
  its kept.json records) and the tip: one unjudged warm-up flight of the previous binary, then
  previous, tip, tip, previous, one GPU lock a flight, all with --ddc <-Ddc, default <repo>/ddc>; a
  line over only on a busy machine in both tip flights is judged side by side against the budget
  file's tolerance.pair floor (a GPU median only: a CPU line and a p99 have none): within completes
  the run (paired, exit 0) unless the previous binary's run already rests on tolerance.pair.chain_most
  pairs in a row; dearer on steady sides is red (pair-over, exit 1); anything else stays
  inconclusive (4). A tip flight over on a quiet machine is red whatever the pair. -FromSummaries
  re-reads a kept pair by its `<id>.tip-1.jsonl` (with -Previous for the chains); a pair never
  re-baselines.

  For every run of the budget file (or those -Run names) it waits for a quiet machine, takes the
  machine-wide GPU lock, looks at the machine once more, runs `engine-view --offscreen --benchmark`
  with the run's scene, path, resolution and flags, releases the lock, and compares the summary's
  `gpu_ms` medians and p99s (and `cpu_ms`, where a run budgets it) with the budget plus the file's
  tolerance (tools/lib/FrameBudget.psm1 has the rule). The per-frame `.jsonl`, `report.md` and
  `report.json` go in -Out (default build/<preset>/frame-budget/<time>/). Each run's line also
  says the frame thread's slow share and its two modes' medians (`report.json`'s `Modes`, as
  numbers), read from the per-frame records; they decide nothing (bench.md, "The frame thread's
  two modes").

  **Start it by itself, not inside `tools/gpu-lock.ps1 run`** (roadmap T525;
  docs/subsystems/gpu_lock.md, "A flight waits for quiet before it asks for the lock"). The wait is
  made with no lock held, up to -WaitQuiet seconds (default 600) for each flight; a machine no longer
  quiet once the lock is had gives the lock back and the wait goes on inside the same limit; at the
  limit the flight is flown as the machine is, and a run over its budget is then inconclusive as it
  always was. engine-view itself is given one look more, five seconds after a busy one, for its own
  load's tail. Under a lock its caller holds the tool refuses to fly, exit 2; with -WaitQuiet 0 it
  waits for nothing and flies under that hold. report.json says what each flight waited and held as
  `lock_turn` (a pair's five as `lock_turns`), and report.md the same in words; neither decides
  anything.

  -GpuShare (off by default) samples other programs' share of the GPU at every look of a pinned
  flight (T230; bench.md, "Other programs' share of the GPU through a flight") and prints it beside
  the verdict; it decides nothing, and stays off until a paired flight shows it free.
  The line of a run held to a budget is followed by its common rise (`report.json`'s `CommonRise`),
  read from the per-frame records with no sampler: the frames on which every pass rose by a like
  amount, and what a p99 that is over alone would be without them (T230; bench.md, "A common rise,
  read from the flight's own records"). It decides nothing either. A run that failed, lost its device
  or its session's state, has no baseline or was reconstructed gets no such line.
  -FrameCpu auto|free|<n> (default auto): each flight's frame thread, engine-view's main thread, is
  pinned to one logical CPU from outside the process before its first frame and looked at every
  two seconds, so the frame thread's slow mode (bench.md, "The frame thread pinned") does not reach
  the median; `auto` is the first logical CPU of the third physical core, from this machine's own
  counts, `free` flies it free as before T221, <n> names one. A pin that cannot be applied or does
  not hold makes the run inconclusive (exit 4) unless it is already over on a quiet machine.

  With ENGINE_BOARD_POWER=1 a flight has the card's watts beside it (T257; docs/subsystems/bench.md,
  "The card's watts beside a flight"): nvidia-smi sampled every 250 ms into `<id>.power.csv` while
  the run flies, reduced over the summary's measured windows only, said under the verdict and
  written into report.json (`BoardPower`) and report.md as a column that is recorded and held to no
  limit. Without it (the default until T259's pairs) the block says it was not sampled and why.

  The budgets hold on one machine, the file's `machine.device`: elsewhere the script measures
  nothing and exits 3 (nvidia-smi names the adapter before anything runs; the summary's `device`
  is checked after each run too). -AnyDevice compares anyway, to read a number, never to gate.

  -FromSummaries <dir> compares the `<id>.jsonl` files a previous run left in <dir> instead of
  flying anything: re-reading a run against a changed budget, or a tolerance, costs no GPU. It
  reads them where they are and writes `report.md` and `report.json` to -Out when one is named
  (so a kept flight is judged again without writing beside it), and into <dir> when none is.

  A run holds a budget per Windows session state, `budgets.locked` and `budgets.unlocked` (T161):
  a locked session idles the card's clocks, so a flight is compared only with the set of the state
  its summary's `machine_state` recorded, and with nothing when the run holds no set for that state
  or the state is unknown or changed during the flight (bench.md, "Frame budgets").

  -Rebaseline replaces each run's budget for the session state it was flown in with what this run
  measured and records who (-By, default the git user), when, why (-Reason, required), the commit,
  the adapter, the session state and the machine's state in its `baseline`; the other state's set is
  left alone, and the old numbers stay in git's history of the file. It refuses a run measured on a
  busy machine unless -AllowBusy, because a busy number is an upper bound and would loosen the
  budget, and a run whose session state is unknown or changed. Commit the file with the change
  that moved the numbers, and say why in the message.

  Exit codes: 0 every run within budget (or re-baselined); 1 a run over budget on a quiet machine,
  a run that failed, or a summary missing a budgeted pass; 2 asked to wait for a quiet machine under
  a lock its caller holds, nothing flown; 3 not the budget's machine; 4 the only
  runs over budget ran on a busy machine (inconclusive: run again when it is quiet); 5 a summary
  that is not a native measurement (ADR-0064: its `reconstruction` block names a provider or an
  internal size below the output's, or its `gpu_ms` is null and its times are under
  `reconstructed`): refused before any number of it is read, never compared and never a baseline;
  6 a run compared with nothing because it holds no budget for its session state, or the state was
  unknown or changed during the flight (inconclusive: fly it in a state it holds, or take one).

  Where it runs and what it costs: docs/ci/what-to-run.md, "Frame budgets".
#>
[CmdletBinding()]
param(
  [string]$Preset = 'msvc-release',
  [string]$Budget = '',
  [string[]]$Run = @(),
  [int]$WaitQuiet = 600,
  [string]$Out = '',
  [string]$Exe = '',
  [string]$FromSummaries = '',
  [switch]$AnyDevice,
  [switch]$Rebaseline,
  [string]$Reason = '',
  [string]$By = '',
  [switch]$AllowBusy,
  [switch]$GpuShare,
  [string]$FrameCpu = 'auto',
  [string]$Previous = '',
  [string]$Ddc = ''
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/MachineLock.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/BoardPower.psm1') -Force
# The wait for a quiet machine and the GPU lock, in that order (T525).
Import-Module (Join-Path $PSScriptRoot 'lib/FlightTurn.psm1') -Force

if (-not $Budget) { $Budget = Join-Path $Root 'content/budgets/frame-budgets.json' }
$plan = Read-FrameBudget -Path $Budget
if ($Rebaseline -and -not $Reason.Trim()) { throw 'frame-budget: -Rebaseline needs -Reason: the budget file records why its numbers moved' }
$Run = @($Run | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$runs = @($plan.runs | Where-Object { $Run.Count -eq 0 -or $_.id -in $Run })
foreach ($id in $Run) { if (-not ($plan.runs | Where-Object { $_.id -eq $id })) { throw "frame-budget: no run '$id' in $Budget" } }

if (-not $Out) {
  $Out = if ($FromSummaries) { $FromSummaries } else { Join-Path $Root ("build/$Preset/frame-budget/" + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
}
New-Item -ItemType Directory -Force -Path $Out | Out-Null

if (-not $FromSummaries) {
  if (-not $Exe) { $Exe = Join-Path $Root ("build/$Preset/bin/engine-view" + $(if ($IsWin) { '.exe' } else { '' })) }
  if (-not (Test-Path $Exe)) { throw "frame-budget: no engine-view at $Exe; build the preset first (tools/dev.ps1 build -Preset $Preset)" }
  # A pair (T253): the previous gated binary's folder, its engine-view checked against the hash
  # tools/after-gate.ps1 recorded when it kept it, and one derived-data root for both sides.
  $previousExe = ''
  $against = ''
  $pairChains = @{}
  if ($Previous) {
    if ($Rebaseline) { throw 'frame-budget: -Previous flies a pair, which judges a difference and never sets a budget' }
    $kept = Read-KeptBinary -Dir $Previous
    if (-not $kept.Ok) { throw "frame-budget: -Previous $($Previous): $($kept.Why)" }
    $previousExe = $kept.Exe
    $against = $kept.Said
    $pairChains = $kept.PairChains
    if (-not $Ddc) { $Ddc = Join-Path $Root 'ddc' }
    Write-Host "frame-budget: each run a pair, a warm-up flight of the previous binary, then previous, tip, tip, previous, against $against; --ddc $Ddc for both"
  }
  # The adapter, before anything is flown: a machine the budgets are not for measures nothing.
  $smi = Get-Command nvidia-smi -ErrorAction SilentlyContinue
  if ($smi -and -not $AnyDevice) {
    $names = @(& $smi.Source --query-gpu=name --format=csv,noheader 2>$null | ForEach-Object { "$_".Trim() } | Where-Object { $_ })
    if ($names.Count -gt 0 -and -not ($names | Where-Object { $_ -eq $plan.machine.device })) {
      Write-Host "frame-budget: skipped: the budgets are $($plan.machine.device)'s and this machine has $($names -join ', ')" -ForegroundColor Yellow
      exit 3
    }
  }
  # A wait inside the caller's hold keeps the card idle (T523, T525). Asked after the adapter, so
  # that another machine is skipped with its own code whoever holds the lock, and before any
  # flight's `prepare`.
  if ($WaitQuiet -gt 0) {
    $refusal = Get-FlightTurnRefusal
    if ($refusal) {
      [Console]::Error.WriteLine("frame-budget: $refusal")
      exit 2
    }
  }
  # The frame thread's CPU for every flight (T221; tools/lib/FrameBudget.psm1, "The flight's frame
  # thread, pinned"): the rule over this machine's counts, a CPU -FrameCpu names, or free.
  $counts = if ($IsWin) { Get-CpuCounts } else { [pscustomobject]@{ Cores = 1; Logical = 1 } }
  $pinCpu = Resolve-FrameCpu -Value $FrameCpu -Cores $counts.Cores -Logical $counts.Logical -CanPin $IsWin
  Write-Host ("frame-budget: {0}" -f $(if ($pinCpu -ge 0) { "the frame thread pinned to logical CPU $pinCpu of $($counts.Logical) ($($counts.Cores) cores; -FrameCpu $FrameCpu)" } else { "the frame thread free (-FrameCpu $FrameCpu)" }))
}

function Get-Measured($summary, [string]$stat) { if ($summary.gpu_ms.total) { [double]$summary.gpu_ms.total.$stat } else { 0.0 } }

# (A re-reading of a pair takes -Previous only for the chains its kept.json records, so a run at the
# chain's end is not read as paired here either.)
if ($FromSummaries -and $Previous) {
  $kept = Read-KeptBinary -Dir $Previous
  if (-not $kept.Ok) { throw "frame-budget: -Previous $($Previous): $($kept.Why)" }
  $against = $kept.Said
  $pairChains = $kept.PairChains
}
if ($null -eq $pairChains) { $pairChains = @{} }

# No material pack: a budget is a function of the tree, never of whether this checkout has fetched
# or generated one (T103; docs/subsystems/materials.md, "Where the hosts find it"). The variable is
# the one default lookup's switch, inherited by every engine-view below; each summary's
# `load.materials` says what the flight resolved, and one that drew with a pack fails. None of the
# budget scenes has a generated mesh that falls back to a pack, so the milliseconds do not move.
$env:ENGINE_DEFAULT_MATERIALS = '0'

# The card's watts beside the budget flights are off unless ENGINE_BOARD_POWER=1 (T257, T259;
# docs/subsystems/bench.md, "The card's watts beside a flight"): flythrough.ps1 samples by default,
# this gate does not until pairs show the sampler leaves a budget's p99 alone.
$sampleWatts = $env:ENGINE_BOARD_POWER -eq '1'
$wattsOff = "not sampled: the budgets fly without the sampler until T259's pairs (ENGINE_BOARD_POWER=1 samples)"

# One flight of a run under its own hold of the GPU lock (one lock per flight, as `tools/dev.ps1
# bench -GpuLock` takes one per executable: another agent waiting for the card gets it between two
# flights rather than after all of them). The hold is the flight's alone: the wait for a quiet
# machine is the turn's, made before the lock is asked for (T525; tools/lib/FlightTurn.psm1), and
# engine-view gets one look more, five seconds after a busy one, since its load's own uploads can
# still stand in the card's utilization when it looks. Its records go to -Jsonl, its output beside
# them as `.log`, its watts as `.power.csv`, its share as `.gpu-share.json`; what the turn waited and
# held is the flight's `Turn`.
function Invoke-BudgetFlight([string]$FlightExe, $r, [string]$Jsonl, [string]$Tag) {
  $stem = $Jsonl -replace '\.jsonl$', ''
  $argv = Get-FrameBudgetArgs -Run $r -Root $Root -Jsonl $Jsonl -WaitQuiet $(if ($WaitQuiet -gt 0) { 5 } else { 0 }) -Ddc $Ddc
  $turn = New-FlightTurn -Purpose "frame budget $($r.id)$(if ($Tag) { " $Tag" })" -WaitQuiet $WaitQuiet
  $pin = $null
  $sampler = $null
  try {
    # A lock not had stops the tool with the lock's own words, as it always did.
    if (-not (Enter-FlightTurn $turn)) { throw $turn.Why }
    $started = Get-Date
    # The card's watts beside the flight (T257), only with ENGINE_BOARD_POWER=1: the budgets
    # judge p99 frame times, and nothing yet shows a 4 Hz driver query leaves a traced flight's
    # p99 alone (T259 owes the pairs). Started inside the `try`, so the `finally` below stops it
    # and releases the lock on every way out; kept as `<id>.power.csv`.
    if ($sampleWatts) { $sampler = Start-BoardPowerSampler -Path "$stem.power.csv" }
    if ($pinCpu -lt 0) {
      $output = @(& $FlightExe @argv 2>&1 | ForEach-Object { "$_" })
      $code = $LASTEXITCODE
    } else {
      # Started as a process the tool holds, so its first thread is pinned before its first frame
      # and looked at every two seconds while it flies (Set-FrameThreadPin, Test-FrameThreadPin).
      $so = "$stem.stdout"
      $se = "$stem.stderr"
      $quoted = @($argv | ForEach-Object { '"' + ("$_" -replace '"', '\"') + '"' })
      $proc = Start-Process -FilePath $FlightExe -ArgumentList $quoted -PassThru -NoNewWindow -RedirectStandardOutput $so -RedirectStandardError $se
      $null = $proc.Handle  # kept, so the exit code is there after the exit
      $pin = Set-FrameThreadPin -Process $proc -Cpu $pinCpu
      # With -GpuShare, other programs' share of the GPU, a sample every look of the flight and not
      # only at its two ends (T230), kept beside the summary as `<id>.gpu-share.json`; it decides nothing.
      $shareSamples = New-Object System.Collections.Generic.List[double]
      $shareAt = New-Object System.Collections.Generic.List[double]
      $flightClock = [Diagnostics.Stopwatch]::StartNew()
      try {
        while (-not $proc.WaitForExit(2000)) {
          Test-FrameThreadPin -Pin $pin -Process $proc
          if ($GpuShare) {
            $look = Read-GpuOthersShare -ExcludePid $proc.Id
            if ($null -ne $look) { $shareSamples.Add([double]$look); $shareAt.Add([math]::Round($flightClock.Elapsed.TotalSeconds, 2)) }
          }
        }
        $proc.WaitForExit()
      } finally { Close-FrameThreadPin $pin }
      if ($GpuShare) {
        @{ samples_pct = @($shareSamples); at_s = @($shareAt); excluded_pid = $proc.Id } | ConvertTo-Json -Depth 3 |
          Set-Content -LiteralPath "$stem.gpu-share.json"
      }
      $code = $proc.ExitCode
      $output = @(@(Get-Content $so -ErrorAction SilentlyContinue) + @(Get-Content $se -ErrorAction SilentlyContinue) | ForEach-Object { "$_" })
      Remove-Item $so, $se -ErrorAction SilentlyContinue
      Write-Host "   $(Format-FramePin $pin)"
    }
  } finally {
    try { Stop-BoardPowerSampler $sampler } finally { Exit-FlightTurn $turn }
  }
  $output | Set-Content "$stem.log"
  Write-Host ('   {0}{1:N0} s, exit {2}' -f $(if ($Tag) { "$Tag`: " } else { '' }), ((Get-Date) - $started).TotalSeconds, $code)
  $record = [pscustomobject](Get-FlightTurnRecord $turn)
  Write-Host "   $(Format-FlightTurn $record)"
  $script:turns += [pscustomobject]@{ Run = $r.id; Flight = $Tag; Turn = $record }
  return [pscustomobject]@{ Code = $code; Output = $output; Pin = $pin; Sampler = $sampler; Turn = $record }
}

# What the flights of a run waited and held, onto its result for report.json: `lock_turn`, the same
# name and fields as in tools/flythrough.ps1's summary.json (T523). A pair's result is several flights'
# together, so it carries each flight's as `lock_turns`, a list of `flight` and `lock_turn`. Recorded
# only: every verdict is made before this is called, and a run nothing was flown for gets neither.
function Add-LockTurn($Result) {
  $mine = @($script:turns | Where-Object { $_.Run -eq $Result.Id })
  if ($mine.Count -eq 0) { return }
  if (-not $mine[0].Flight) {
    $Result | Add-Member -NotePropertyName lock_turn -NotePropertyValue $mine[0].Turn -Force
  } else {
    $each = @($mine | ForEach-Object { [pscustomobject]@{ flight = $_.Flight; lock_turn = $_.Turn } })
    $Result | Add-Member -NotePropertyName lock_turns -NotePropertyValue $each -Force
  }
}

# A flight that drew nothing to judge: another adapter (engine-view's exit 3) or a failure.
function Get-FlightFailure($r, $flight) {
  if ($flight.Code -eq 3) {
    return [pscustomobject]@{ Id = $r.id; Verdict = 'device'; Device = ''; Quiet = $false; Rows = @(); Missing = @(); MachineState = 'engine-view cannot draw here' }
  }
  if ($flight.Code -ne 0) {
    $flight.Output | Select-Object -Last 5 | ForEach-Object { Write-Warning $_ }
    return [pscustomobject]@{ Id = $r.id; Verdict = 'failed'; Device = ''; Quiet = $false; Rows = @(); Missing = @(); MachineState = "engine-view exited $($flight.Code)" }
  }
  return $null
}

# One flight's records judged against the run's budget: { Result, Summary } (Summary $null when the
# flight left nothing to judge). $flight is $null for a re-reading (-FromSummaries).
function Get-FlightResult($r, [string]$Jsonl, $flight) {
  $failed = { param([string]$why) [pscustomobject]@{ Result = [pscustomobject]@{ Id = $r.id; Verdict = 'failed'; Device = ''; Quiet = $false; Rows = @(); Missing = @(); MachineState = $why }; Summary = $null } }
  if (-not (Test-Path $Jsonl)) { return (& $failed "no $Jsonl") }
  $summary = Get-Content $Jsonl | Select-Object -Last 1 | ConvertFrom-Json
  $pack = if ($summary.PSObject.Properties['load'] -and $summary.load -and $summary.load.PSObject.Properties['materials']) { "$($summary.load.materials)" } else { '' }
  if ($pack) { return (& $failed "drew with the material pack $pack; a budget draws with none") }
  # The frame records beside the summary, for the frame thread's modes, which the verdict says and
  # never judges (T221; tools/lib/FrameBudget.psm1, Get-CpuModes).
  $frames = Read-FrameCpu -Path $Jsonl
  $pin = if ($flight) { $flight.Pin } else { $null }
  # The share sampled through the flight, from the flight's own record (a re-reading reads the file
  # the flight left); a flight with no record of it is judged as before (T230).
  $share = $null
  $shareFile = $Jsonl -replace '\.jsonl$', '.gpu-share.json'
  if (Test-Path -LiteralPath $shareFile) {
    $kept = Get-Content -LiteralPath $shareFile -Raw | ConvertFrom-Json
    $share = Get-GpuShareSummary -Samples @($kept.samples_pct | ForEach-Object { [double]$_ })
  }
  $result = Test-FrameBudgetRun -Budget $plan -Run $r -Summary $summary -Frames $frames -Pin $pin -GpuShare $share
  if ($AnyDevice -and $result.Verdict -eq 'device') {
    $saved = $plan.machine.device
    $plan.machine.device = $result.Device
    $result = Test-FrameBudgetRun -Budget $plan -Run $r -Summary $summary -Frames $frames -Pin $pin -GpuShare $share
    $plan.machine.device = $saved
  }
  # The board's watts over the measured frames (T257), from the flight's own sampler file (a
  # re-reading reads the one the flight left): recorded beside the verdict, held to no limit.
  $power = if (-not $flight) {
    Get-BoardPower -Path ($Jsonl -replace '\.jsonl$', '.power.csv') -Summary $summary
  } elseif (-not $sampleWatts) {
    Get-BoardPowerWindow -Samples @() -Absent $wattsOff
  } else { Get-BoardPower -Sampler $flight.Sampler -Summary $summary }
  $result | Add-Member -NotePropertyName BoardPower -NotePropertyValue $power -Force
  # The frames on which every pass rose by a like amount, from the flight's own records (T230):
  # recorded beside the verdict, which is already made, and a reading that fails is a block saying so.
  $rise = try { Get-CommonRise -Frames (Read-FramePasses -Path $Jsonl) -Rows @($result.Rows) }
          catch { Get-CommonRise -Absent "the records could not be read: $($_.Exception.Message)" }
  $result | Add-Member -NotePropertyName CommonRise -NotePropertyValue $rise -Force
  return [pscustomobject]@{ Result = $result; Summary = $summary }
}

# A run's verdict on the console, with the rows over their limits and, for a pair, its side-by-side rows.
function Write-RunLine($r, $result, $summary) {
  if ($result.Verdict -eq 'reconstructed') { Write-Host "   $($r.id): refused: $($result.MachineState)" -ForegroundColor Red; return }
  if ($result.Verdict -in @('failed', 'device') -and $null -eq $summary) { Write-Host "   $($r.id): $($result.Verdict); $($result.MachineState)" -ForegroundColor Red; return }
  if ($result.Verdict -in @('nobaseline', 'session', 'device')) {
    # Compared with nothing (T161): the measured total is said, and no limit beside it.
    Write-Host ('   {0}: {1}; total {2:N3} / {3:N3} ms (median / p99); {4}' -f $r.id, $result.Verdict,
      (Get-Measured $summary 'median'), (Get-Measured $summary 'p99'), $result.MachineState) -ForegroundColor Yellow
    return
  }
  $set = Get-SessionBudget $r $result.Session
  $overRows = @($result.Rows | Where-Object { $_.Over })
  $line = '   {0}: {1}; total {2:N3} / {3:N3} ms (median / p99) against {4:N3} / {5:N3}, {6}; {7}' -f $r.id, $result.Verdict,
    (Get-Measured $summary 'median'), (Get-Measured $summary 'p99'), [double]$set.gpu_ms.total.median, [double]$set.gpu_ms.total.p99, $result.Compared, $result.MachineState
  Write-Host $line -ForegroundColor $(if ($result.Verdict -in @('pass', 'paired')) { 'Green' } elseif ($result.Verdict -eq 'busy') { 'Yellow' } else { 'Red' })
  # The frame thread's modes, said beside the verdict and deciding nothing (T221).
  if ($result.PSObject.Properties['Modes'] -and $null -ne $result.Modes) { Write-Host "     $(Format-CpuModes $result.Modes)" }
  Write-Host "     board power (recorded, no limit): $(Format-BoardPower $result.BoardPower)"
  # Never a throw (T230): this runs before report.json is written.
  foreach ($said in @(Get-CommonRiseLines $result.CommonRise)) { Write-Host "     $said" }
  foreach ($row in $overRows) {
    Write-Host ('     over: {0} {1} {2:N3} ms, budget {3:N3}, limit {4:N3}' -f $row.Line, $row.Stat, $row.Measured, $row.Budget, $row.Limit) -ForegroundColor Red
  }
  if ($result.PSObject.Properties['Pair'] -and $null -ne $result.Pair) {
    foreach ($p in @($result.Pair.Rows)) {
      $n = { param($v) if ($null -eq $v) { '-' } else { '{0:N3}' -f [double]$v } }
      Write-Host ('     pair: {0} {1} previous {2}, {3}; tip {4}, {5}; tip - previous {6}, floor {7}: {8}' -f $p.Line, $p.Stat,
        (& $n @($p.Previous)[0]), (& $n @($p.Previous)[1]), (& $n @($p.Tip)[0]), (& $n @($p.Tip)[1]), (& $n $p.Difference), (& $n $p.Floor), $p.State)
    }
  }
}

$results = @()
$summaries = @{}
$turns = @()  # each flight's turn on the GPU, in the order flown (Invoke-BudgetFlight)
foreach ($r in $runs) {
  # A re-reading reads the records where they are and writes its report to -Out (T221: a kept
  # flight is judged again without writing into the directory that keeps it).
  $dir = if ($FromSummaries) { $FromSummaries } else { $Out }
  # A pair (T253) flies with -Previous; a re-reading finds one by its tip's records.
  $paired = if ($FromSummaries) { Test-Path -LiteralPath (Get-PairJsonl $dir $r.id 'tip' 1) } else { [bool]$Previous }
  if (-not $FromSummaries) {
    Write-Host "== $($r.id)$(if ($paired) { ' (a pair: previous, tip, tip, previous)' })" -ForegroundColor Cyan
    # A run whose scene names files the tree does not commit says how to write them: `prepare` is
    # a program of the preset's bin/ and its arguments, run from the repository root before the
    # lock is taken (the static world's kit: `engine-content static-kit`, roadmap T130).
    if ($r.PSObject.Properties['prepare'] -and $r.prepare) {
      $tool = Join-Path (Split-Path $Exe) ("$(@($r.prepare)[0])" + $(if ($IsWin) { '.exe' } else { '' }))
      $prep = @(@($r.prepare) | Select-Object -Skip 1 | ForEach-Object { "$_" })
      Push-Location $Root
      try { $prepared = @(& $tool @prep 2>&1 | ForEach-Object { "$_" }); $pcode = $LASTEXITCODE } finally { Pop-Location }
      if ($pcode -ne 0) {
        $prepared | Select-Object -Last 5 | ForEach-Object { Write-Warning $_ }
        $results += [pscustomobject]@{ Id = $r.id; Verdict = 'failed'; Device = ''; Quiet = $false; Rows = @(); Missing = @(); MachineState = "prepare exited $pcode" }
        continue
      }
    }
  }
  if (-not $paired) {
    $jsonl = Join-Path $dir "$($r.id).jsonl"
    $flight = $null
    if (-not $FromSummaries) {
      $flight = Invoke-BudgetFlight $Exe $r $jsonl ''
      $fail = Get-FlightFailure $r $flight
      if ($fail) { $results += $fail; continue }
    }
    $judged = Get-FlightResult $r $jsonl $flight
    $results += $judged.Result
    if ($null -ne $judged.Summary -and $judged.Result.Verdict -ne 'failed') { $summaries[$r.id] = $judged.Summary }
    Write-RunLine $r $judged.Result $judged.Summary
    continue
  }
  # The pair: previous, tip, tip, previous, each its own flight under its own lock. A tip flight that
  # fails fails the run; a previous one that fails leaves the pair unread (Test-FrameBudgetPair).
  $flown = @{}
  $tipFailed = $null
  foreach ($f in (Get-PairFlights)) {
    $tag = "$($f.Side)-$($f.N)"
    $jsonl = Get-PairJsonl $dir $r.id $f.Side $f.N
    if (-not $f.Judged) {
      # The previous binary's warm-up flight: flown and kept, never read as a side.
      if (-not $FromSummaries) { $null = Invoke-BudgetFlight $previousExe $r $jsonl $tag }
      continue
    }
    $flight = $null
    if (-not $FromSummaries) {
      $flight = Invoke-BudgetFlight $(if ($f.Exe -eq 'tip') { $Exe } else { $previousExe }) $r $jsonl $tag
      $fail = Get-FlightFailure $r $flight
      if ($fail) {
        if ($f.Side -eq 'tip') { $tipFailed = $fail; break }
        $flown[$tag] = [pscustomobject]@{ Result = $fail; Summary = $null }
        continue
      }
    }
    $flown[$tag] = Get-FlightResult $r $jsonl $flight
  }
  if ($tipFailed) { $results += $tipFailed; Write-RunLine $r $tipFailed $null; continue }
  $tips = @($flown['tip-1'], $flown['tip-2'])
  $bad = @($tips | Where-Object { $null -eq $_.Summary }) | Select-Object -First 1
  if ($bad) { $results += $bad.Result; Write-RunLine $r $bad.Result $null; continue }
  $prevs = @($flown['previous-1'], $flown['previous-2'])
  $result = Test-FrameBudgetPair -Budget $plan -Run $r -TipResults @($tips | ForEach-Object { $_.Result }) -TipSummaries @($tips | ForEach-Object { $_.Summary }) `
    -PreviousResults @($prevs | ForEach-Object { $_.Result }) -PreviousSummaries @($prevs | Where-Object { $null -ne $_.Summary } | ForEach-Object { $_.Summary }) -Against $against `
    -Chain $(if ($pairChains.ContainsKey("$($r.id)")) { [int]$pairChains["$($r.id)"] } else { 0 })
  $results += $result
  Write-RunLine $r $result $tips[0].Summary
}

$report =@("# Frame budgets: $(Split-Path -Leaf $Budget) on $($plan.machine.device)", '',
            "engine-view $Exe, $(Get-Date -Format 'yyyy-MM-dd HH:mm'). Tolerance: GPU median +$($plan.tolerance.gpu.median.pct)% +$($plan.tolerance.gpu.median.ms) ms, p99 +$($plan.tolerance.gpu.p99.pct)% +$($plan.tolerance.gpu.p99.ms) ms; CPU median +$($plan.tolerance.cpu.median.pct)% +$($plan.tolerance.cpu.median.ms) ms, p99 +$($plan.tolerance.cpu.p99.pct)% +$($plan.tolerance.cpu.p99.ms) ms.", '')
$report += Format-FrameBudgetReport -Results $results -Budget $plan
foreach ($result in $results) { Add-LockTurn $result }
if ($turns.Count -gt 0) {
  $report += @('', 'Each flight''s turn on the GPU (docs/subsystems/gpu_lock.md, "A flight waits for quiet before it asks for the lock"):', '')
  $report += @($turns | ForEach-Object { "- $($_.Run)$(if ($_.Flight) { " $($_.Flight)" }): $(Format-FlightTurn $_.Turn)" })
}
$report -join "`n" | Set-Content (Join-Path $Out 'report.md')
$results | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'report.json')

if ($Rebaseline) {
  if (-not $By) {
    $By = "$(& git -C $Root config user.name 2>$null)".Trim()
    if (-not $By) { $By = Get-MachineLockOwner }
  }
  $commit = "$(& git -C $Root rev-parse --short HEAD 2>$null)".Trim()
  if ("$(& git -C $Root status --porcelain 2>$null)".Trim()) { $commit += ' (with uncommitted changes)' }
  $changed = 0
  foreach ($r in $runs) {
    $res = $results | Where-Object { $_.Id -eq $r.id } | Select-Object -First 1
    if (-not $summaries.ContainsKey($r.id) -or $res.Verdict -in @('failed', 'device', 'malformed', 'reconstructed', 'session')) {
      Write-Warning "frame-budget: $($r.id) not re-baselined: $($res.Verdict)$(if ($res.Verdict -eq 'session') { " ($($res.MachineState))" })"
      continue
    }
    if (-not $res.Quiet -and -not $AllowBusy) {
      Write-Warning "frame-budget: $($r.id) not re-baselined: the machine was busy ($($res.MachineState)); -AllowBusy takes it anyway"
      continue
    }
    # The flight's own session state's set, and only that one: the other state's stays as it was.
    Set-FrameBudgetBaseline -Run $r -Summary $summaries[$r.id] -By $By -Reason $Reason -Commit $commit | Out-Null
    Write-Host "   $($r.id): the $($res.Session) baseline taken; the run now holds $(Format-RunSessions $r)" -ForegroundColor Cyan
    $changed++
  }
  $plan | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $Budget -Encoding utf8NoBOM
  Write-Host "frame-budget: re-baselined $changed of $($runs.Count) runs in $Budget; commit it with the reason" -ForegroundColor Cyan
  Write-Host "results: $Out"
  exit $(if ($changed -eq $runs.Count) { 0 } else { 1 })
}

$code = Get-FrameBudgetExitCode -Results $results
$word = @{ 0 = 'within budget'; 1 = 'OVER BUDGET or failed'; 3 = 'not the budget''s machine: skipped'; 4 = 'over budget on a busy machine: inconclusive, run again when it is quiet'
           5 = 'REFUSED: a summary is not a native measurement (ADR-0064); a budget is measured with reconstruction off at the output''s size'
           6 = 'INCONCLUSIVE: a run was compared with nothing, because it holds no budget for the session state it was flown in, or its state was unknown or changed during the flight (T161); fly it in a state it holds, or take that state''s baseline' }[$code]
$paired = @($results | Where-Object { $_.Verdict -eq 'paired' }).Count
Write-Host "frame-budget: $word ($(@($results | Where-Object { $_.Verdict -eq 'pass' }).Count) of $($results.Count) runs pass$(if ($paired) { ", $paired completed by a pair" }))"
Write-Host "results: $Out"
exit $code
