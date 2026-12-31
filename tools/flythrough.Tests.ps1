#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for a flight's turn on the GPU (tools/lib/FlightTurn.psm1, roadmap T523) and for
  tools/flythrough.ps1 taking one per run. Runs under CTest as `tools.flythrough`.

.DESCRIPTION
  No GPU, no engine-view, no nvidia-smi, and never the machine's own lock: the lock is a file in the
  test's scratch directory (ENGINE_GPU_LOCK), a look at the machine is a script that reads its answers
  from a list (ENGINE_MACHINE_LOOK), and engine-view is a script that prints one summary line. Both
  stand-ins write what they were asked and whether the lock was held at that moment into one log, so a
  case reads the order of the waits, the lock and the flight off it: `look free`, `look held`,
  `fly held`. First the turn by itself, with looks a twentieth of a second apart, then the tool.

      pwsh tools/flythrough.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/MachineLock.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/FlightTurn.psm1') -Force
$tool = Join-Path $PSScriptRoot 'flythrough.ps1'

# The caller's own settings are not this test's (as tools/machine-lock.Tests.ps1 has it, T140), and
# the board's sampler is off: it would start the machine's nvidia-smi beside a stand-in flight.
$callerEnvironment = @{}
foreach ($name in 'ENGINE_GPU_LOCK', 'ENGINE_GPU_LOCK_OWNER', 'ENGINE_GPU_LOCK_HOLDER', 'ENGINE_MACHINE_LOOK',
                  'ENGINE_BOARD_POWER', 'ENGINE_BOARD_LINK', 'FLIGHT_TEST_LOOKS', 'FLIGHT_TEST_CODES', 'FLIGHT_TEST_LOG') {
  $callerEnvironment[$name] = [Environment]::GetEnvironmentVariable($name)
  [Environment]::SetEnvironmentVariable($name, $null)
}

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$scratch = Join-Path ([IO.Path]::GetTempPath()) "engine-flythrough-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $scratch | Out-Null

function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    Write-Host "       the log: $(Get-Steps)"
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

# Both stand-ins say where the lock is: free, held (by the process the environment names, which is
# this run's), or another's.
$state = @'
$state = if (-not (Test-Path -LiteralPath $env:ENGINE_GPU_LOCK)) { 'free' }
  elseif ((Get-Content -LiteralPath $env:ENGINE_GPU_LOCK -Raw | ConvertFrom-Json).pid -eq $env:ENGINE_GPU_LOCK_HOLDER) { 'held' }
  else { 'other' }
'@
# A look takes the list's first line and leaves the last one standing.
$lookStub = Join-Path $scratch 'look-stub.ps1'
@($state, @'
$looks = @(Get-Content -LiteralPath $env:FLIGHT_TEST_LOOKS)
if ($looks.Count -gt 1) { $looks[1..($looks.Count - 1)] | Set-Content -LiteralPath $env:FLIGHT_TEST_LOOKS }
"look $state" | Add-Content -LiteralPath $env:FLIGHT_TEST_LOG
$looks[0]
'@) | Set-Content $lookStub
# A flight takes an exit code the same way; 0 prints the summary line engine-view ends with.
$viewStub = Join-Path $scratch 'view-stub.ps1'
@($state, @'
$codes = @(Get-Content -LiteralPath $env:FLIGHT_TEST_CODES)
if ($codes.Count -gt 1) { $codes[1..($codes.Count - 1)] | Set-Content -LiteralPath $env:FLIGHT_TEST_CODES }
$purpose = if ($state -eq 'free') { '' } else { (Get-Content -LiteralPath $env:ENGINE_GPU_LOCK -Raw | ConvertFrom-Json).purpose }
"fly $state [$purpose] $($args -join ' ')" | Add-Content -LiteralPath $env:FLIGHT_TEST_LOG
if ($codes[0] -eq 'throw') { throw 'the stand-in does not start' }
if ($codes[0] -ne '0') { exit [int]$codes[0] }
$line = [ordered]@{ format = 'engine.flythrough.v1'; views = 'single'; frames = 10; repeats = 1; quiet = $true; device = 'Test GPU 9000'
  gpu_ms = @{ total = @{ median = 2.0; p95 = 2.1; p99 = 2.2 }; cull = @{ median = 0.1 }; hw = @{ median = 0.5 }; sw = @{ median = 0.0 }; hiz = @{ median = 0.0 }; resolve = @{ median = 1.0 }; rt = @{ median = 0.0 } }
  visible_pairs = @{ median = 10 }; measured = @() } | ConvertTo-Json -Depth 6 -Compress
$i = [array]::IndexOf($args, '--benchmark')
if ($i -ge 0) { $line | Set-Content -LiteralPath $args[$i + 1] }
$line
exit 0
'@) | Set-Content $viewStub

$quiet = '1.5, 2'
$busy = '64.0, 2'
$case = 0
# A case's own lock, answers and log.
function Start-Case([string[]]$Looks, [string[]]$Codes = @('0')) {
  $script:case++
  $env:ENGINE_GPU_LOCK = Join-Path $scratch "case$($script:case).lock"
  $env:FLIGHT_TEST_LOOKS = Join-Path $scratch "case$($script:case).looks"
  $env:FLIGHT_TEST_CODES = Join-Path $scratch "case$($script:case).codes"
  $env:FLIGHT_TEST_LOG = Join-Path $scratch "case$($script:case).log"
  $Looks | Set-Content -LiteralPath $env:FLIGHT_TEST_LOOKS
  $Codes | Set-Content -LiteralPath $env:FLIGHT_TEST_CODES
}
function Get-Log {
  if (-not $env:FLIGHT_TEST_LOG -or -not (Test-Path -LiteralPath $env:FLIGHT_TEST_LOG)) { return @() }
  return @(Get-Content -LiteralPath $env:FLIGHT_TEST_LOG)
}
# The log's steps, `look free; look held; fly held`.
function Get-Steps { return (@(Get-Log | ForEach-Object { ($_ -split ' ')[0..1] -join ' ' }) -join '; ') }
function New-Turn([double]$WaitQuiet, [switch]$RequireQuiet, [double]$LockTimeoutMinutes = 1) {
  return (New-FlightTurn -Purpose 'a test''s flight' -WaitQuiet $WaitQuiet -RequireQuiet:$RequireQuiet -LockTimeoutMinutes $LockTimeoutMinutes -LookSeconds 0.05 -SettleSeconds 0.01)
}
function Test-LockFile { return (Test-Path -LiteralPath $env:ENGINE_GPU_LOCK) }
# Somebody else's live lock.
function Write-OtherLock([double]$Minutes = 30) {
  $now = [DateTime]::UtcNow
  $body = [ordered]@{
    owner = 'somebody-else'; purpose = 'a bake'; pid = 4321
    started = (ConvertTo-MachineLockTime $now); expires = (ConvertTo-MachineLockTime $now.AddMinutes($Minutes)); host = 'TESTHOST'
  } | ConvertTo-Json -Compress
  [IO.File]::WriteAllText($env:ENGINE_GPU_LOCK, $body)
}

try {
  $env:ENGINE_BOARD_POWER = '0'
  $env:ENGINE_MACHINE_LOOK = $lookStub

  Write-Host 'a turn: quiet first, then the lock'
  Start-Case @($quiet)
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn; $during = Test-LockFile } finally { Exit-FlightTurn $turn }
  Test-That 'a quiet machine is seen with no lock held, and once more with it' { $entered -and $during -and (Get-Steps) -eq 'look free; look held' }
  Test-That 'and the lock is given back' { -not (Test-LockFile) -and $null -eq $turn.Session }
  $record = Get-FlightTurnRecord $turn
  Test-That 'the record has the wait, the hold and the last look' {
    $record.held_by -eq 'this run' -and $record.wait_quiet_limit_s -eq 30 -and $turn.QuietSeconds -gt 0 -and $turn.HeldSeconds -gt 0 -and
    $record.handed_back -eq 0 -and $record.looks -eq 2 -and $record.last_look_quiet -and $record.last_others_cpu_pct -eq 1.5 -and $record.last_gpu_util_pct -eq 2
  }
  $held = $turn.HeldSeconds
  Exit-FlightTurn $turn
  Test-That 'giving it back twice counts it once' { $turn.HeldSeconds -eq $held }

  Start-Case @($busy, $busy, $quiet)
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'a busy machine is waited out with no lock held' { $entered -and (Get-Steps) -eq 'look free; look free; look free; look held' -and $turn.QuietSeconds -ge 0.1 }

  Start-Case @($quiet, $busy, $quiet, $quiet)
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'no longer quiet with the lock in hand: it goes back, and the wait begins again without it' {
    $entered -and (Get-Steps) -eq 'look free; look held; look free; look held' -and $turn.HandedBack -eq 1
  }

  Start-Case @('1.5, 97', $quiet)
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'a card busy with work that is over is read again, and the second reading counts' {
    $entered -and (Get-Steps) -eq 'look free; look free; look held' -and $turn.Looks -eq 2 -and $turn.HandedBack -eq 0
  }

  Start-Case @('1.5, 97', '1.5, -', $quiet)
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'a second reading that failed leaves the first: the card is still busy' {
    $entered -and (Get-Steps) -eq 'look free; look free; look free; look held' -and $turn.Looks -eq 3 -and $turn.HandedBack -eq 0
  }
  Start-Case @('64.0, 97', '-, 2', $quiet)
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'and the CPU is the first look''s whatever the second says of it' {
    $entered -and (Get-Steps) -eq 'look free; look free; look free; look held' -and $turn.Looks -eq 3
  }

  Start-Case @('-, -')
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'a machine nobody can read is not a loud one' { $entered -and $turn.HandedBack -eq 0 -and $null -eq (Get-FlightTurnRecord $turn).last_gpu_util_pct }

  Write-Host 'a turn: the limit'
  Start-Case @($busy)
  $turn = New-Turn 0.3
  try { $entered = Enter-FlightTurn $turn; $during = Test-LockFile } finally { Exit-FlightTurn $turn }
  Test-That 'never quiet: at the limit the lock is taken and the machine flown as it is' {
    $entered -and $during -and (Get-Steps) -notmatch 'held' -and $turn.QuietSeconds -ge 0.3 -and -not $turn.LastQuiet
  }
  Start-Case @($busy)
  $turn = New-Turn 0.3 -RequireQuiet
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'never quiet and quiet required: nothing is flown and the lock was never asked for' {
    -not $entered -and $turn.LockSeconds -eq 0 -and $turn.Why -match 'not quiet within 0\.3 s' -and -not $turn.LockRefused -and -not (Test-LockFile)
  }
  Start-Case (@($quiet, $busy) * 40)
  $turn = New-Turn 0.4 -RequireQuiet
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'quiet only until the lock is had: the rounds end at the same limit' {
    -not $entered -and $turn.HandedBack -ge 1 -and $turn.HandedBack -le 12 -and -not (Test-LockFile)
  }
  Start-Case @($busy)
  $turn = New-Turn 0
  try { $entered = Enter-FlightTurn $turn; $during = Test-LockFile } finally { Exit-FlightTurn $turn }
  Test-That 'no wait asked for: the lock, and no look at all' { $entered -and $during -and (Get-Steps) -eq '' }
  $turn = New-FlightTurn -Purpose 'x' -WaitQuiet 10 -LookSeconds 5
  Test-That 'a flight that refused a busy machine may ask again until its holds spend the limit' {
    (Request-FlightTurnAgain $turn) -and -not (Request-FlightTurnAgain $turn) -and $turn.HandedBack -eq 1
  }

  Write-Host 'a turn: somebody''s lock'
  Start-Case @($quiet)
  Write-OtherLock
  $before = [IO.File]::ReadAllText($env:ENGINE_GPU_LOCK)
  $turn = New-Turn 30 -LockTimeoutMinutes 0.01
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'another''s hold is waited for in the lock''s line and not looked at' {
    -not $entered -and (Get-Steps) -eq '' -and $turn.LockRefused -and $turn.Why -match 'gave up' -and $turn.LockSeconds -gt 0.3
  }
  Test-That 'and is left as it was' { [IO.File]::ReadAllText($env:ENGINE_GPU_LOCK) -eq $before }
  # The first look of all is then the one with the lock in hand. The hold ends by its own lease here,
  # five to six seconds away (the lock counts in whole seconds), so that a machine that stalls does not
  # see it end before the turn has read it.
  Start-Case @($busy, $quiet)
  Write-OtherLock 0.1
  $turn = New-Turn 30
  try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
  Test-That 'and when it ends on a busy machine the lock goes back before anything flies' {
    $entered -and (Get-Steps) -eq 'look held; look free; look held' -and $turn.HandedBack -eq 1 -and -not (Test-LockFile)
  }

  Start-Case @($quiet)
  Test-That 'nothing is in the way of a caller that holds nothing' { (Get-FlightTurnRefusal) -eq '' }
  $script:inside = $null
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $refusal = Get-FlightTurnRefusal
    $turn = New-Turn 0
    try { $entered = Enter-FlightTurn $turn } finally { Exit-FlightTurn $turn }
    $script:inside = [pscustomobject]@{ Refusal = $refusal; Entered = $entered; Record = (Get-FlightTurnRecord $turn); StillThere = (Test-LockFile) }
  }
  Test-That 'a caller''s hold is named with the way out of it' { $inside.Refusal -match 'a wrapper' -and $inside.Refusal -match 'without tools/gpu-lock\.ps1 run' -and $inside.Refusal -match '-WaitQuiet 0' }
  Test-That 'and with no wait it is flown under, counted as the caller''s and left to it' {
    $inside.Entered -and $inside.Record.held_by -eq 'the caller' -and $inside.Record.held_s -eq 0 -and $inside.StillThere -and -not (Test-LockFile)
  }

  Write-Host 'a turn: the stand-in for the machine'
  $env:ENGINE_MACHINE_LOOK = Join-Path $scratch 'no-such-look.ps1'
  Test-That 'one that is not there stops the caller, and is never read as quiet' {
    try { $null = Get-MachineLook; $false } catch { $_.Exception.Message -match 'names no file' }
  }
  $env:ENGINE_MACHINE_LOOK = $lookStub
  Start-Case @('quiet')
  Test-That 'nor is one that says nothing readable' {
    try { $null = Get-MachineLook; $false } catch { $_.Exception.Message -match "said 'quiet'" }
  }

  Write-Host 'the arithmetic of the real look, over counters of the test''s own'
  # The module's readers are replaced inside the module, so neither the machine nor this process is
  # read: a machine of 36 threads, half of it busy with others through the 250 ms window, and a type
  # whose compile costs this process one second of processor time. The module is loaded afresh after.
  $module = Get-Module FlightTurn
  $others = & $module {
    $script:fake = [pscustomobject]@{ Own = 5.0; Idle = 100.0; Total = 200.0; Compiled = $false }
    function script:Initialize-SystemTimesApi {
      if ($script:fake.Compiled) { return }
      $script:fake.Compiled = $true
      $script:fake.Own += 1.0; $script:fake.Total += 36.0; $script:fake.Idle += 35.0
    }
    function script:Read-OwnCpuTime { return $script:fake.Own }
    function script:Read-MachineCpuTime { return [pscustomobject]@{ Idle = $script:fake.Idle; Total = $script:fake.Total } }
    function script:Start-Sleep([int]$Milliseconds) { $script:fake.Total += 9.0; $script:fake.Idle += 4.5 }
    Get-OthersCpuPct
    Get-OthersCpuPct
  }
  Test-That 'the first look counts the others'' CPU as the second does: no compile lies inside it' {
    @($others).Count -eq 2 -and [Math]::Abs($others[0] - 50.0) -lt 0.001 -and [Math]::Abs($others[1] - 50.0) -lt 0.001
  }
  Import-Module (Join-Path $PSScriptRoot 'lib/FlightTurn.psm1') -Force
  $header = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../foundation/bench/include/foundation/bench/machine_state.h') -Raw
  $limits = & (Get-Module FlightTurn) { $script:QuietOthersCpuPct; $script:QuietGpuUtilPct }
  Test-That 'quiet is the harness''s two figures' {
    $header -match 'struct QuietThresholds \{\s*f64 others_cpu_pct = ([\d.]+);\s*f64 gpu_util_pct = ([\d.]+);' -and
    [double]$Matches[1] -eq $limits[0] -and [double]$Matches[2] -eq $limits[1]
  }

  Write-Host 'tools/flythrough.ps1'
  $common = @('-Exe', $viewStub, '-Resolutions', '640x360')
  Start-Case @($busy, $quiet)
  $out = Join-Path $scratch 'plain'
  $said = (Invoke-TestScript $tool @common -Occlusion 'on,off' -WaitQuiet 120 -Out $out).Out
  $code = $LASTEXITCODE
  Test-That 'each run waits with no lock held, looks with it, flies, and gives it back before the next' {
    $code -eq 0 -and (Get-Steps) -eq 'look free; look free; look held; fly held; look free; look held; fly held' -and -not (Test-LockFile)
  }
  $flown = @(Get-Log | Where-Object { $_ -like 'fly *' })
  Test-That 'the lock names the run' { $flown[0].Contains('[flythrough: substitute-640x360-occlusion-on]') -and $flown[1].Contains('[flythrough: substitute-640x360-occlusion-off]') }
  Test-That 'engine-view is not given the wait: one look more at most, and no refusal nobody asked for' {
    $flown[0] -match '--wait-quiet 5( |$)' -and $flown[0] -notmatch '--wait-quiet 120' -and $flown[0] -notmatch '--require-quiet'
  }
  $turns = @(Get-Content (Join-Path $out 'summary.json') -Raw | ConvertFrom-Json) | ForEach-Object { $_.lock_turn }
  Test-That 'summary.json says how long each run waited and how long it held the lock' {
    @($turns).Count -eq 2 -and $turns[0].waited_quiet_s -ge 4.9 -and $turns[0].wait_quiet_limit_s -eq 120 -and $turns[0].held_by -eq 'this run' -and
    $null -ne $turns[0].held_s -and $null -ne $turns[0].waited_lock_s -and $turns[1].waited_quiet_s -lt $turns[0].waited_quiet_s
  }
  Test-That 'and summary.md and the console say it in words' {
    (Get-Content (Join-Path $out 'summary.md') -Raw) -match '- 640x360, occlusion on: waited \d+\.\d s for a quiet machine \(limit 120 s\)' -and $said -match 'held it \d+\.\d s'
  }

  Start-Case @($quiet)
  $out = Join-Path $scratch 'wrapped'
  $script:wrapped = $null
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $before = [IO.File]::ReadAllText($env:ENGINE_GPU_LOCK)
    $r = Invoke-TestScript $tool @common -Occlusion on -Out $out
    $script:wrapped = [pscustomobject]@{ Code = $r.Code; Err = $r.Err; Same = ([IO.File]::ReadAllText($env:ENGINE_GPU_LOCK) -eq $before) }
  }
  Test-That 'inside a caller''s hold it refuses to start: exit 2, a line that says how to call it, nothing made or flown' {
    $wrapped.Code -eq 2 -and $wrapped.Err -match 'without tools/gpu-lock\.ps1 run' -and $wrapped.Same -and (Get-Steps) -eq '' -and -not (Test-Path $out)
  }
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $r = Invoke-TestScript $tool @common -Occlusion on -WaitQuiet 0 -Out $out
    $script:wrapped = [pscustomobject]@{ Code = $r.Code; StillThere = (Test-LockFile) }
  }
  Test-That 'and with -WaitQuiet 0 it flies under that hold, with no look and no wait passed on' {
    $wrapped.Code -eq 0 -and $wrapped.StillThere -and (Get-Steps) -eq 'fly held' -and @(Get-Log)[0].Contains('[a wrapper]') -and @(Get-Log)[0] -notmatch '--wait-quiet' -and
    @(Get-Content (Join-Path $out 'summary.json') -Raw | ConvertFrom-Json)[0].lock_turn.held_by -eq 'the caller'
  }

  Start-Case @($quiet) @('4', '0')
  $out = Join-Path $scratch 'again'
  $null = Invoke-TestScript $tool @common -Occlusion on -WaitQuiet 120 -RequireQuiet -Out $out
  $code = $LASTEXITCODE
  Test-That 'quiet required and found busy after the load: the lock goes back and the run waits again' {
    $code -eq 0 -and (Get-Steps) -eq 'look free; look held; fly held; look free; look held; fly held' -and @(Get-Log)[2] -match '--require-quiet' -and
    @(Get-Content (Join-Path $out 'summary.json') -Raw | ConvertFrom-Json)[0].lock_turn.handed_back -eq 1
  }
  Start-Case @($quiet) @('4')
  $null = Invoke-TestScript $tool @common -Occlusion on -WaitQuiet 5 -RequireQuiet -Out (Join-Path $scratch 'spent')
  $code = $LASTEXITCODE
  Test-That 'and once the limit is spent it is a failed run' { $code -eq 1 -and (Get-Steps) -eq 'look free; look held; fly held' -and -not (Test-LockFile) }

  Start-Case @($quiet) @('3', '0')
  $null = Invoke-TestScript $tool @common -Occlusion 'on,off' -WaitQuiet 120 -RequireQuiet -Out (Join-Path $scratch 'failed')
  $code = $LASTEXITCODE
  Test-That 'a flight that failed otherwise is not flown again: the lock goes back and the matrix goes on' {
    $code -eq 1 -and (Get-Steps) -eq 'look free; look held; fly held; look free; look held; fly held' -and -not (Test-LockFile)
  }
  Start-Case @($quiet) @('throw')
  $null = Invoke-TestScript $tool @common -Occlusion on -WaitQuiet 120 -Out (Join-Path $scratch 'thrown')
  $code = $LASTEXITCODE
  Test-That 'an error in the middle of a flight gives the lock back too' { $code -eq 1 -and (Get-Steps) -eq 'look free; look held; fly held' -and -not (Test-LockFile) }

  Start-Case @($quiet)
  Write-OtherLock
  $said = (Invoke-TestScript $tool @common -Occlusion 'on,off' -LockTimeoutMinutes 0.01 -Out (Join-Path $scratch 'queued')).Out
  $code = $LASTEXITCODE
  Test-That 'a lock not had in time ends the matrix: exit 1, one run named, nothing flown' {
    $code -eq 1 -and (Get-Steps) -eq '' -and [regex]::Matches($said, 'was not flown').Count -eq 1 -and $said -match 'the matrix stops here'
  }

  Start-Case @($quiet)
  $path = Join-Path $scratch 'camera-path.json'
  '{ "markers": [] }' | Set-Content $path
  $null = Invoke-TestScript $tool -Exe $viewStub -CameraPath $path -Markers -Out (Join-Path $scratch 'markers')
  $code = $LASTEXITCODE
  Test-That 'the marker runs take the lock each and wait for no quiet' { $code -eq 0 -and (Get-Steps) -eq 'fly held; fly held' -and -not (Test-LockFile) }
  Test-That 'no child was lost after the last check above' { $true }
} finally {
  foreach ($name in $callerEnvironment.Keys) { [Environment]::SetEnvironmentVariable($name, $callerEnvironment[$name]) }
  Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
