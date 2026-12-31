#requires -Version 7
<#
.SYNOPSIS
  A flight's turn on the GPU (roadmap T523): the wait for a quiet machine with no lock held, then the
  machine-wide GPU lock, then one more look, then the flight. tools/flythrough.ps1 takes one per run,
  tools/frame-budget.ps1 one per flight and tools/hdr-measure.ps1 one for all its pictures (T525).

.DESCRIPTION
  A measured flight wants two things: a machine nobody else is loading, and the card to itself. The
  first can take ten minutes to come and the second is what everybody else is waiting for, so the wait
  for the first is made before the second is asked for. A wait inside the lock keeps the card idle for
  as long as the machine is loud, and it can feed itself: what makes the machine loud may be a build
  whose tests are waiting for that very lock.

      $turn = New-FlightTurn -Purpose 'flythrough: ...' -WaitQuiet 600
      try {
        if (Enter-FlightTurn $turn) { <fly> } else { <$turn.Why says why it did not> }
      } finally { Exit-FlightTurn $turn }
      Get-FlightTurnRecord $turn          # what it waited and what it held, for the flight's record

  The order, and what each step may cost:

    1. Wait for quiet, no lock held: a look, then one every -LookSeconds, until one is quiet or
       -WaitQuiet seconds are spent. While somebody else holds the GPU lock nothing is looked at: the
       card is busy by definition, and the turn goes to stand in the lock's line, which costs nobody
       anything and keeps its place.
    2. Ask for the lock (tools/lib/MachineLock.psm1), at most -LockTimeoutMinutes over the turn's life.
    3. Look once more with the lock held, because the line can be long and the machine has moved on.
       Quiet: the caller flies. Not quiet: the lock goes back at once and the turn returns to 1.
    4. The seconds of 1 add up over every round, and a round that gave the lock back waits one look's
       time at least, so a machine that is never quiet ends the turn at the limit and not in a circle.

  At the limit the turn does what `engine-view --wait-quiet` does: it takes the lock and flies the
  machine as it is, and the flight's own machine state says so. With -RequireQuiet it flies nothing,
  and never asks for the lock at all if the limit went in step 1.

  Quiet is the harness's rule (foundation/bench/machine_state.h, `QuietThresholds`): other processes at
  10 % of the CPU or less and the card at 20 % or less, and a figure nobody can read makes nothing
  loud. A card that reads busy is read again a second later and that reading counts if there is one (a
  second reading that failed leaves the first), since the counter covers up to a second that is over
  (`k_gpu_utilization_period_ms`): the last holder's final frames, or this script's own last flight,
  are not somebody's load.

  ENGINE_MACHINE_LOOK names a script that stands in for the machine, for the tests: its last line is
  `<others' CPU %>, <GPU %>`, `-` for a figure that is not known. Then neither the counters nor
  nvidia-smi are read.
#>

Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'MachineLock.psm1')

# `QuietThresholds` in foundation/bench/machine_state.h, which engine-view judges the flight by.
$script:QuietOthersCpuPct = 10.0
$script:QuietGpuUtilPct = 20.0
$script:CpuWindowMs = 250   # the harness's own sample window

# GetSystemTimes, in 100 ns units like a process's TotalProcessorTime. The kernel time includes the
# idle time, so kernel + user is the machine's total.
function Initialize-SystemTimesApi {
  if (-not $IsWindows -or ('EngineFlightTurn.Cpu' -as [type])) { return }
  Add-Type -TypeDefinition @'
namespace EngineFlightTurn {
  public static class Cpu {
    [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetSystemTimes(out long idle, out long kernel, out long user);
    public static long[] Read() {
      long idle, kernel, user;
      return GetSystemTimes(out idle, out kernel, out user) ? new long[] { idle, kernel + user } : null;
    }
  }
}
'@
}

# This process's processor time, in the unit Read-MachineCpuTime counts in: 100 ns on Windows, a
# hundredth of a second elsewhere.
function Read-OwnCpuTime {
  $me = [Diagnostics.Process]::GetCurrentProcess()
  try { $ticks = [double]$me.TotalProcessorTime.Ticks } finally { $me.Dispose() }
  if ($IsWindows) { return $ticks }
  return $ticks / 100000.0
}

# The machine's idle and total processor time, or $null where they cannot be read.
function Read-MachineCpuTime {
  if ($IsWindows) {
    $t = [EngineFlightTurn.Cpu]::Read()
    if ($null -eq $t) { return $null }
    return [pscustomobject]@{ Idle = [double]$t[0]; Total = [double]$t[1] }
  }
  if (-not (Test-Path -LiteralPath '/proc/stat')) { return $null }
  # "cpu user nice system idle iowait irq softirq steal ...", in hundredths of a second; the guest
  # figures behind them are inside `user` already.
  $f = @(([IO.File]::ReadAllText('/proc/stat') -split "`n")[0] -split '\s+' | Select-Object -Skip 1 -First 8)
  if ($f.Count -lt 8) { return $null }
  $total = ($f | ForEach-Object { [double]$_ } | Measure-Object -Sum).Sum
  return [pscustomobject]@{ Idle = [double]$f[3] + [double]$f[4]; Total = $total }
}

# Both at one moment. The type is compiled before either is read: compiled between them, at a
# process's first look, its processor time would lie between the two readings of this process and
# not between the two of the machine, and be taken off what the others used.
function Read-CpuCounters {
  Initialize-SystemTimesApi
  $own = Read-OwnCpuTime
  $machine = Read-MachineCpuTime
  if ($null -eq $machine) { return $null }
  return [pscustomobject]@{ Idle = $machine.Idle; Total = $machine.Total; Own = $own }
}

# Other processes' share of the machine's CPU over a quarter of a second, or $null.
function Get-OthersCpuPct {
  $a = Read-CpuCounters
  if ($null -eq $a) { return $null }
  Start-Sleep -Milliseconds $script:CpuWindowMs
  $b = Read-CpuCounters
  if ($null -eq $b -or $b.Total -le $a.Total) { return $null }
  $busy = ($b.Total - $a.Total) - ($b.Idle - $a.Idle) - ($b.Own - $a.Own)
  return [Math]::Max(0.0, 100.0 * $busy / ($b.Total - $a.Total))
}

# The first card's utilization by nvidia-smi, or $null: no nvidia-smi, an error, `[N/A]`.
function Get-GpuUtilPct {
  $smi = Get-Command nvidia-smi -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($null -eq $smi) { return $null }
  $said = @(& $smi.Source '--query-gpu=utilization.gpu' '--format=csv,noheader,nounits' 2>$null)
  if ($LASTEXITCODE -ne 0 -or $said.Count -eq 0 -or "$($said[0])" -notmatch '^\s*(\d+)\s*$') { return $null }
  return [double]$Matches[1]
}

function ConvertTo-LookNumber([string]$Text) {
  if ($Text -eq '-') { return $null }
  return [double]::Parse($Text, [Globalization.CultureInfo]::InvariantCulture)
}

# One look at the machine: OthersCpuPct and GpuUtilPct, each $null where it is not known.
function Get-MachineLook {
  [CmdletBinding()]
  param()
  $standIn = $env:ENGINE_MACHINE_LOOK
  if (-not $standIn) {
    return [pscustomobject]@{ OthersCpuPct = (Get-OthersCpuPct); GpuUtilPct = (Get-GpuUtilPct) }
  }
  # A stand-in that is not there, or says nothing readable, stops the caller: read as "unknown" it
  # would be a quiet machine nobody had looked at.
  if (-not (Test-Path -LiteralPath $standIn)) { throw "flight turn: ENGINE_MACHINE_LOOK names no file: $standIn" }
  $line = "$(& $standIn | Select-Object -Last 1)"
  if ($line -notmatch '^\s*(-|\d+(?:\.\d+)?)\s*,\s*(-|\d+(?:\.\d+)?)\s*$') {
    throw "flight turn: ENGINE_MACHINE_LOOK said '$line', not '<others' CPU %>, <GPU %>'"
  }
  $cpu = $Matches[1]
  $gpu = $Matches[2]
  return [pscustomobject]@{ OthersCpuPct = (ConvertTo-LookNumber $cpu); GpuUtilPct = (ConvertTo-LookNumber $gpu) }
}

function Test-QuietGpu($Look) { return ($null -eq $Look.GpuUtilPct -or $Look.GpuUtilPct -le $script:QuietGpuUtilPct) }

function Test-QuietMachine($Look) {
  return ((Test-QuietGpu $Look) -and ($null -eq $Look.OthersCpuPct -or $Look.OthersCpuPct -le $script:QuietOthersCpuPct))
}

function Format-MachineLook($Look) {
  $say = { param($v) if ($null -eq $v) { 'not known' } else { [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:N1} %', $v) } }
  return "other processes' CPU $(& $say $Look.OthersCpuPct), the card $(& $say $Look.GpuUtilPct)"
}

<#
  A turn not yet taken. -WaitQuiet 0 is no wait and no look: the lock, then the flight. -LockPath is
  the machine's lock (ENGINE_GPU_LOCK, or the protocol's path) unless a test names another.
#>
function New-FlightTurn {
  [CmdletBinding()]
  param(
    [Parameter(Mandatory)] [string]$Purpose,
    [double]$WaitQuiet = 600,
    [switch]$RequireQuiet,
    [string]$LockPath = '',
    [double]$LockTimeoutMinutes = 240,
    [double]$LookSeconds = 5,
    [double]$SettleSeconds = 1
  )
  if (-not $LockPath) { $LockPath = Get-MachineLockPath -Kind gpu }
  return [pscustomobject]@{
    Purpose = $Purpose; WaitQuiet = $WaitQuiet; RequireQuiet = [bool]$RequireQuiet; LockPath = $LockPath
    LockTimeoutMinutes = $LockTimeoutMinutes; LookSeconds = $LookSeconds; SettleSeconds = $SettleSeconds
    QuietSeconds = 0.0      # waiting for quiet, no lock held
    RefusedSeconds = 0.0    # holds a flight refused as busy, counted against the same limit
    LockSeconds = 0.0       # standing in the lock's line
    HeldSeconds = 0.0       # holding the lock, over every hold
    LastHoldSeconds = 0.0
    HandedBack = 0; Looks = 0; LastLook = $null; LastQuiet = $null
    HeldBy = 'nobody'; Session = $null; Clock = $null
    LockRefused = $false; Why = ''
  }
}

function Get-TurnSecondsLeft($Turn) { return ($Turn.WaitQuiet - $Turn.QuietSeconds - $Turn.RefusedSeconds) }

# One look for a turn, and whether it was quiet. A busy card is read again a second later (above), and
# as in the harness (`sample_after_own_gpu_work`) only the card's figure is the second look's: the
# first look's CPU stands, and so does its card where the second reading failed, since a reading
# that failed says nothing about who was using the card.
function Read-TurnLook($Turn) {
  $look = Get-MachineLook
  if (-not (Test-QuietGpu $look)) {
    Start-Sleep -Milliseconds ([int]($Turn.SettleSeconds * 1000))
    $again = Get-MachineLook
    if ($null -ne $again.GpuUtilPct) { $look.GpuUtilPct = $again.GpuUtilPct }
  }
  $Turn.Looks++
  $Turn.LastLook = $look
  $Turn.LastQuiet = Test-QuietMachine $look
  return $Turn.LastQuiet
}

# Sleeps one look's time, or what is left of the limit when that is less, and counts it.
function Wait-TurnLook($Turn) {
  $seconds = [Math]::Min($Turn.LookSeconds, (Get-TurnSecondsLeft $Turn))
  if ($seconds -le 0) { return }
  $clock = [Diagnostics.Stopwatch]::StartNew()
  try { Start-Sleep -Milliseconds ([int][Math]::Ceiling($seconds * 1000)) }
  finally { $Turn.QuietSeconds += $clock.Elapsed.TotalSeconds }
}

# Step 1. 'quiet'; 'line' when somebody else holds the lock, so its line is the place to wait; or
# 'spent' when the limit is.
function Wait-TurnQuiet($Turn) {
  $said = $false
  while ($true) {
    if ((Get-TurnSecondsLeft $Turn) -le 0) { return 'spent' }
    if ((Read-MachineLock -Path $Turn.LockPath).Blocking -and $null -eq (Get-MachineLockHeldForThisRun -Path $Turn.LockPath)) { return 'line' }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    try { $quiet = Read-TurnLook $Turn } finally { $Turn.QuietSeconds += $clock.Elapsed.TotalSeconds }
    if ($quiet) { return 'quiet' }
    if (-not $said) {
      Write-Host ("flight turn: waiting for a quiet machine, up to {0:N0} s more, with the GPU lock not held; {1}" -f (Get-TurnSecondsLeft $Turn), (Format-MachineLook $Turn.LastLook)) -ForegroundColor Yellow
      $said = $true
    }
    Wait-TurnLook $Turn
  }
}

# Step 2. $false when the lock was not had, with Why and LockRefused set. A lock this run's caller
# holds is used as it is, and a machine without the protocol has none: both are `$true`.
function Open-TurnLock($Turn) {
  $clock = [Diagnostics.Stopwatch]::StartNew()
  try {
    $minutes = [Math]::Max(0.0, $Turn.LockTimeoutMinutes - $Turn.LockSeconds / 60)
    $Turn.Session = Open-MachineLockSession -Kind gpu -Path $Turn.LockPath -Purpose $Turn.Purpose -TimeoutMinutes $minutes
  } catch {
    $Turn.LockRefused = $true
    $Turn.Why = $_.Exception.Message
    return $false
  } finally { $Turn.LockSeconds += $clock.Elapsed.TotalSeconds }
  $Turn.HeldBy = if ($null -ne $Turn.Session.Handle) { 'this run' }
    elseif ($null -ne (Get-MachineLockHeldForThisRun -Path $Turn.LockPath)) { 'the caller' }
    else { 'nobody' }
  $Turn.Clock = [Diagnostics.Stopwatch]::StartNew()
  return $true
}

# Takes the turn: $true with the lock held and the flight due now, or $false with nothing held and
# `Why` saying why. Call it inside the `try` whose `finally` calls Exit-FlightTurn.
function Enter-FlightTurn {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Turn)
  $Turn.Why = ''
  while ($true) {
    $wait = if ($Turn.WaitQuiet -gt 0) { Wait-TurnQuiet $Turn } else { 'none' }
    if ($wait -eq 'spent') {
      if ($Turn.RequireQuiet) {
        $Turn.Why = "the machine was not quiet within $($Turn.WaitQuiet) s$(if ($null -ne $Turn.LastLook) { ": $(Format-MachineLook $Turn.LastLook)" })"
        return $false
      }
      Write-Host "flight turn: not quiet after $($Turn.WaitQuiet) s; flying the machine as it is" -ForegroundColor Yellow
    }
    if (-not (Open-TurnLock $Turn)) { return $false }
    if ($wait -in @('none', 'spent')) { return $true }
    if (Read-TurnLook $Turn) { return $true }
    Exit-FlightTurn $Turn
    $Turn.HandedBack++
    Write-Host "flight turn: no longer quiet with the lock in hand ($(Format-MachineLook $Turn.LastLook)); the lock is given back" -ForegroundColor Yellow
    Wait-TurnLook $Turn
  }
}

# Gives the lock back. Idempotent, and safe on a turn that holds nothing.
function Exit-FlightTurn {
  [CmdletBinding()]
  param($Turn)
  if ($null -eq $Turn -or $null -eq $Turn.Session) { return }
  try { Close-MachineLockSession -Session $Turn.Session }
  finally {
    $Turn.Session = $null
    $Turn.LastHoldSeconds = $Turn.Clock.Elapsed.TotalSeconds
    # The caller's hold is not this run's to count.
    if ($Turn.HeldBy -eq 'this run') { $Turn.HeldSeconds += $Turn.LastHoldSeconds }
  }
}

<#
  Whether a flight that itself refused a busy machine (engine-view's exit 4 under --require-quiet,
  after its load) has time left to try again. The hold it refused counts against the same limit, one
  look's time at least, so the rounds end. Call it after Exit-FlightTurn.
#>
function Request-FlightTurnAgain {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Turn)
  if ($Turn.WaitQuiet -le 0) { return $false }
  $Turn.RefusedSeconds += [Math]::Max($Turn.LastHoldSeconds, $Turn.LookSeconds)
  if ((Get-TurnSecondsLeft $Turn) -le 0) { return $false }
  $Turn.HandedBack++
  return $true
}

<#
  Why a tool that waits for quiet may not start: its caller holds the GPU lock for it, so the wait
  would be made inside the hold after all. '' when nothing is in the way. The way out is the
  caller's: start the tool without the wrapper, or pass no wait. -Round is what the tool takes the
  lock round, for the line it prints: each flight, unless it says otherwise.
#>
function Get-FlightTurnRefusal {
  [CmdletBinding()]
  param([string]$LockPath = '', [string]$Round = 'each flight')
  if (-not $LockPath) { $LockPath = Get-MachineLockPath -Kind gpu }
  $held = Get-MachineLockHeldForThisRun -Path $LockPath
  if ($null -eq $held) { return '' }
  return "the GPU lock is already held for this run by pid $($held.Pid) ($($held.Purpose)), so the wait for a quiet machine would keep the card idle. " +
    "Start it without tools/gpu-lock.ps1 run: it takes the lock itself, round $Round. To fly at once under the lock as it is held, pass -WaitQuiet 0"
}

# What the turn cost, for the flight's record: seconds waited with no lock, seconds in the line,
# seconds held, and the last look.
function Get-FlightTurnRecord {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Turn)
  $round = { param($v) if ($null -eq $v) { $null } else { [Math]::Round([double]$v, 1) } }
  $look = $Turn.LastLook
  return [ordered]@{
    waited_quiet_s = (& $round $Turn.QuietSeconds)
    wait_quiet_limit_s = (& $round $Turn.WaitQuiet)
    waited_lock_s = (& $round $Turn.LockSeconds)
    held_s = (& $round $Turn.HeldSeconds)
    held_by = $Turn.HeldBy
    handed_back = $Turn.HandedBack
    looks = $Turn.Looks
    last_look_quiet = $Turn.LastQuiet
    last_others_cpu_pct = $(if ($null -eq $look) { $null } else { & $round $look.OthersCpuPct })
    last_gpu_util_pct = $(if ($null -eq $look) { $null } else { & $round $look.GpuUtilPct })
  }
}

# The record in one line.
function Format-FlightTurn($Record) {
  $c = [Globalization.CultureInfo]::InvariantCulture
  $held = switch ($Record.held_by) {
    'this run' { [string]::Format($c, 'held it {0:F1} s', $Record.held_s) }
    'the caller' { "flew under the caller's hold" }
    default { 'held no lock' }
  }
  $back = if ($Record.handed_back -gt 0) { ", gave it back $($Record.handed_back) time$(if ($Record.handed_back -ne 1) { 's' }) to wait again" } else { '' }
  return [string]::Format($c, 'waited {0:F1} s for a quiet machine (limit {1:F0} s) and {2:F1} s for the GPU lock, {3}{4}',
    $Record.waited_quiet_s, $Record.wait_quiet_limit_s, $Record.waited_lock_s, $held, $back)
}

Export-ModuleMember -Function Get-MachineLook, New-FlightTurn, Enter-FlightTurn, Exit-FlightTurn,
  Request-FlightTurnAgain, Get-FlightTurnRefusal, Get-FlightTurnRecord, Format-FlightTurn
