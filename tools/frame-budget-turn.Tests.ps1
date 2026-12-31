#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for how tools/frame-budget.ps1 takes its turn on the GPU (roadmap T525): the wait for a quiet
  machine before the lock, one hold a flight, and nothing of it in a verdict. Runs under CTest as
  `tools.frame_budget_turn`.

.DESCRIPTION
  No GPU, no engine-view, no nvidia-smi (-AnyDevice asks for no adapter), and never the machine's own
  lock: the lock is a file in the test's scratch directory (ENGINE_GPU_LOCK), a look at the machine is a
  script that reads its answers from a list (ENGINE_MACHINE_LOOK), and engine-view is a script that
  writes one summary. Both stand-ins write whether the lock was held at that moment into one log, so a
  case reads the order of the waits, the lock and the flights off it: `look free`, `look held`,
  `fly held`. The turn itself is held by tools/flythrough.Tests.ps1, and the gate's rules by
  tools/frame-budget.Tests.ps1. The frame thread is left free: a pin wants a program and not a script.

      pwsh tools/frame-budget-turn.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/MachineLock.psm1') -Force
$tool = Join-Path $PSScriptRoot 'frame-budget.ps1'

# The caller's own settings are not this test's, and the board's sampler stays off.
$callerEnvironment = @{}
foreach ($name in 'ENGINE_GPU_LOCK', 'ENGINE_GPU_LOCK_OWNER', 'ENGINE_GPU_LOCK_HOLDER', 'ENGINE_MACHINE_LOOK', 'ENGINE_BOARD_POWER',
                  'BUDGET_TEST_LOOKS', 'BUDGET_TEST_LOG', 'BUDGET_TEST_SUMMARY', 'BUDGET_TEST_CODES') {
  $callerEnvironment[$name] = [Environment]::GetEnvironmentVariable($name)
  [Environment]::SetEnvironmentVariable($name, $null)
}

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$scratch = Join-Path ([IO.Path]::GetTempPath()) "engine-frame-budget-turn-$([guid]::NewGuid().ToString('N'))"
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
$looks = @(Get-Content -LiteralPath $env:BUDGET_TEST_LOOKS)
if ($looks.Count -gt 1) { $looks[1..($looks.Count - 1)] | Set-Content -LiteralPath $env:BUDGET_TEST_LOOKS }
"look $state" | Add-Content -LiteralPath $env:BUDGET_TEST_LOG
$looks[0]
'@) | Set-Content $lookStub
# A flight takes an exit code the same way; 0 leaves a frame's record and the case's summary.
$viewStub = Join-Path $scratch 'view-stub.ps1'
@($state, @'
$codes = @(Get-Content -LiteralPath $env:BUDGET_TEST_CODES)
if ($codes.Count -gt 1) { $codes[1..($codes.Count - 1)] | Set-Content -LiteralPath $env:BUDGET_TEST_CODES }
$purpose = if ($state -eq 'free') { '' } else { (Get-Content -LiteralPath $env:ENGINE_GPU_LOCK -Raw | ConvertFrom-Json).purpose }
"fly $state [$purpose] $($args -join ' ')" | Add-Content -LiteralPath $env:BUDGET_TEST_LOG
if ($codes[0] -eq 'throw') { throw 'the stand-in does not start' }
if ($codes[0] -ne '0') { exit [int]$codes[0] }
$i = [array]::IndexOf($args, '--benchmark')
@('{"repeat":0,"frame":0}', (Get-Content -LiteralPath $env:BUDGET_TEST_SUMMARY -Raw).Trim()) | Set-Content -LiteralPath $args[$i + 1]
exit 0
'@) | Set-Content $viewStub

# Two runs, each held to 2.0 ms a frame in a locked session: the limit is 2.25.
$set = @{
  gpu_ms = @{ total = @{ median = 2.0; p99 = 4.0 } }; cpu_ms = @{ median = 0.5; p99 = 1.0 }
  baseline = @{ date = '2026-12-28'; by = 'test'; reason = 'the test''s own' }
}
$budgetRun = { param([string]$id) @{
    id = $id; scene = 'content/test-scenes/x/scene.json'; path = 'content/test-scenes/x/camera-path.json'
    width = 1920; height = 1080; views = 'single'; repeat = 1; warmup = 30; args = @('--shadows', 'csm'); budgets = @{ locked = $set }
  } }
$budgetFile = Join-Path $scratch 'budgets.json'
@{
  format = 'engine.frame-budgets.v2'
  machine = @{ device = 'Test GPU 9000'; name = 'the test machine'; preset = 'msvc-release' }
  tolerance = @{ gpu = @{ median = @{ pct = 10; ms = 0.05 }; p99 = @{ pct = 20; ms = 0.1 } }; cpu = @{ median = @{ pct = 25; ms = 0.1 }; p99 = @{ pct = 50; ms = 0.5 } } }
  runs = @((& $budgetRun 'first'), (& $budgetRun 'second'))
} | ConvertTo-Json -Depth 12 | Set-Content $budgetFile

$quiet = '1.5, 2'
$busy = '64.0, 2'
$case = 0
# A case's own lock, answers and log; -Total and -Busy are what the flight's own summary says.
function Start-Case([string[]]$Looks, [string[]]$Codes = @('0'), [double]$Total = 2.0, [switch]$Busy) {
  $script:case++
  $env:ENGINE_GPU_LOCK = Join-Path $scratch "case$($script:case).lock"
  $env:BUDGET_TEST_LOOKS = Join-Path $scratch "case$($script:case).looks"
  $env:BUDGET_TEST_CODES = Join-Path $scratch "case$($script:case).codes"
  $env:BUDGET_TEST_LOG = Join-Path $scratch "case$($script:case).log"
  $env:BUDGET_TEST_SUMMARY = Join-Path $scratch "case$($script:case).summary"
  $Looks | Set-Content -LiteralPath $env:BUDGET_TEST_LOOKS
  $Codes | Set-Content -LiteralPath $env:BUDGET_TEST_CODES
  $end = @{ cpu_others_pct = $(if ($Busy) { 64.0 } else { 3.0 }); gpu_util_pct = 2; session_locked = $true }
  @{
    format = 'engine.flythrough.v1'; device = 'Test GPU 9000'; quiet = (-not $Busy); identity = 'abc'; frames = 1; repeats = 1
    gpu_ms = @{ total = @{ median = $Total; p99 = 2.5 } }; cpu_ms = @{ median = 0.5; p99 = 1.0 }; machine_state = @{ start = $end; end = $end }
  } | ConvertTo-Json -Depth 8 -Compress | Set-Content -LiteralPath $env:BUDGET_TEST_SUMMARY
}
function Get-Log {
  if (-not $env:BUDGET_TEST_LOG -or -not (Test-Path -LiteralPath $env:BUDGET_TEST_LOG)) { return @() }
  return @(Get-Content -LiteralPath $env:BUDGET_TEST_LOG)
}
function Get-Steps { return (@(Get-Log | ForEach-Object { ($_ -split ' ')[0..1] -join ' ' }) -join '; ') }
function Test-LockFile { return (Test-Path -LiteralPath $env:ENGINE_GPU_LOCK) }
function Read-Report([string]$Out) { return , @(Get-Content -LiteralPath (Join-Path $Out 'report.json') -Raw | ConvertFrom-Json) }

try {
  $env:ENGINE_BOARD_POWER = '0'
  $env:ENGINE_MACHINE_LOOK = $lookStub
  $common = @('-Budget', $budgetFile, '-Exe', $viewStub, '-AnyDevice', '-FrameCpu', 'free')

  Write-Host 'a flight''s turn'
  Start-Case @($busy, $quiet)
  $out = Join-Path $scratch 'plain'
  $said = (Invoke-TestScript $tool @common -WaitQuiet 120 -Out $out).Out
  $code = $LASTEXITCODE
  Test-That 'each flight waits with no lock held, looks with it, flies, and gives it back before the next' {
    $code -eq 0 -and (Get-Steps) -eq 'look free; look free; look held; fly held; look free; look held; fly held' -and -not (Test-LockFile)
  }
  $flown = @(Get-Log | Where-Object { $_ -like 'fly *' })
  Test-That 'in the budget file''s order, the lock naming the run as it did' { $flown.Count -eq 2 -and $flown[0].Contains('[frame budget first]') -and $flown[1].Contains('[frame budget second]') }
  Test-That 'engine-view is not given the wait: one look more at most' { $flown[0] -match '--wait-quiet 5( |$)' -and $flown[0] -notmatch '--wait-quiet 120' -and $flown[0] -match '--shadows csm' }
  $report = Read-Report $out
  Test-That 'report.json says how long each flight waited and held, by the flight tool''s names' {
    $report.Count -eq 2 -and $report[0].lock_turn.waited_quiet_s -ge 4.9 -and $report[0].lock_turn.wait_quiet_limit_s -eq 120 -and $report[0].lock_turn.looks -eq 3 -and
    $report[0].lock_turn.held_by -eq 'this run' -and $null -ne $report[0].lock_turn.held_s -and $null -ne $report[0].lock_turn.waited_lock_s -and
    $report[1].lock_turn.looks -eq 2 -and $report[1].lock_turn.waited_quiet_s -lt $report[0].lock_turn.waited_quiet_s
  }
  Test-That 'beside every field it had' {
    $have = @($report[0].PSObject.Properties.Name)
    -not (@('Id', 'Verdict', 'Device', 'Quiet', 'Rows', 'Missing', 'MachineState', 'BoardPower', 'CommonRise') | Where-Object { $_ -cnotin $have }) -and $report[0].Verdict -eq 'pass'
  }
  Test-That 'and report.md and the console say it in words' {
    (Get-Content (Join-Path $out 'report.md') -Raw) -match '- first: waited \d+\.\d s for a quiet machine \(limit 120 s\)' -and $said -match 'held it \d+\.\d s'
  }

  Start-Case @($busy)
  $out = Join-Path $scratch 'spent'
  $null = Invoke-TestScript $tool @common -Run first -WaitQuiet 5 -Out $out
  $code = $LASTEXITCODE
  Test-That 'never quiet: at the limit it is flown as the machine is, and within budget is a pass' {
    $code -eq 0 -and (Get-Steps) -match '^(look free; )+fly held$' -and (Read-Report $out)[0].lock_turn.last_look_quiet -eq $false
  }

  Write-Host 'the verdict is the flight''s own summary''s, whatever the turn saw'
  Start-Case @($quiet) -Total 2.3
  $out = Join-Path $scratch 'over-quiet'
  $null = Invoke-TestScript $tool @common -Run first -WaitQuiet 120 -Out $out
  $code = $LASTEXITCODE
  Test-That 'over on a quiet machine is over, exit 1' { $code -eq 1 -and (Read-Report $out)[0].Verdict -eq 'over' -and (Read-Report $out)[0].lock_turn.held_by -eq 'this run' }
  Start-Case @($quiet) -Total 2.3 -Busy
  $out = Join-Path $scratch 'over-busy'
  $null = Invoke-TestScript $tool @common -Run first -WaitQuiet 120 -Out $out
  $code = $LASTEXITCODE
  Test-That 'over on a machine its summary calls busy is inconclusive, exit 4, though both looks were quiet' {
    $code -eq 4 -and (Read-Report $out)[0].Verdict -eq 'busy' -and (Read-Report $out)[0].lock_turn.last_look_quiet
  }

  Write-Host 'a caller''s hold'
  Start-Case @($quiet)
  $out = Join-Path $scratch 'wrapped'
  $script:wrapped = $null
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $r = Invoke-TestScript $tool @common -Out $out
    $script:wrapped = [pscustomobject]@{ Code = $r.Code; Err = $r.Err; StillThere = (Test-LockFile) }
  }
  Test-That 'inside it the tool refuses to wait: exit 2, a line that says how to call it, nothing flown or reported' {
    $wrapped.Code -eq 2 -and $wrapped.Err -match 'without tools/gpu-lock\.ps1 run' -and $wrapped.Err -match '-WaitQuiet 0' -and $wrapped.StillThere -and
    (Get-Steps) -eq '' -and -not (Test-Path (Join-Path $out 'report.json'))
  }
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $r = Invoke-TestScript $tool @common -Run first -WaitQuiet 0 -Out $out
    $script:wrapped = [pscustomobject]@{ Code = $r.Code; StillThere = (Test-LockFile) }
  }
  Test-That 'with -WaitQuiet 0 it flies under that hold, with no look and no wait passed on' {
    $wrapped.Code -eq 0 -and $wrapped.StillThere -and (Get-Steps) -eq 'fly held' -and @(Get-Log)[0].Contains('[a wrapper]') -and @(Get-Log)[0] -notmatch '--wait-quiet' -and
    (Read-Report $out)[0].lock_turn.held_by -eq 'the caller'
  }
  $again = Join-Path $scratch 'wrapped-again'
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $r = Invoke-TestScript $tool -Budget $budgetFile -Run first -FromSummaries $out -Out $again
    $script:wrapped = [pscustomobject]@{ Code = $r.Code }
  }
  Test-That 'and a re-reading, which waits for nothing, is refused by nobody and records no turn' {
    $wrapped.Code -eq 0 -and (Get-Steps) -eq 'fly held' -and $null -eq (Read-Report $again)[0].PSObject.Properties['lock_turn'] -and
    (Get-Content (Join-Path $again 'report.md') -Raw) -notmatch 'turn on the GPU'
  }

  Write-Host 'a flight that ends badly'
  Start-Case @($quiet) @('5', '0')
  $out = Join-Path $scratch 'failed'
  $null = Invoke-TestScript $tool @common -WaitQuiet 120 -Out $out
  $code = $LASTEXITCODE
  Test-That 'the lock goes back, the next run is flown, and the failed one has its turn on record' {
    $code -eq 1 -and (Get-Steps) -eq 'look free; look held; fly held; look free; look held; fly held' -and -not (Test-LockFile) -and
    (Read-Report $out)[0].Verdict -eq 'failed' -and (Read-Report $out)[0].lock_turn.held_by -eq 'this run' -and (Read-Report $out)[1].Verdict -eq 'pass'
  }
  Start-Case @($quiet) @('throw')
  $null = Invoke-TestScript $tool @common -WaitQuiet 120 -Out (Join-Path $scratch 'thrown')
  $code = $LASTEXITCODE
  Test-That 'an error in the middle of a flight gives the lock back too' { $code -eq 1 -and (Get-Steps) -eq 'look free; look held; fly held' -and -not (Test-LockFile) }

  Write-Host 'a pair''s record'
  # A pair flies a kept binary by its program's name, which no script can stand in for on Windows, so
  # the function that writes the record is taken out of the tool and given five flights' turns.
  $ast = [System.Management.Automation.Language.Parser]::ParseFile($tool, [ref]$null, [ref]$null)
  $function = $ast.Find({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Add-LockTurn' }, $true)
  . ([scriptblock]::Create($function.Extent.Text))
  $names = @('warmup-0', 'previous-1', 'tip-1', 'tip-2', 'previous-2')
  $turns = @($names | ForEach-Object { [pscustomobject]@{ Run = 'first'; Flight = $_; Turn = [pscustomobject]@{ held_s = 40.0 + [array]::IndexOf($names, $_) } } })
  $turns += [pscustomobject]@{ Run = 'second'; Flight = 'tip-1'; Turn = [pscustomobject]@{ held_s = 9.0 } }
  $pair = [pscustomobject]@{ Id = 'first'; Verdict = 'paired' }
  Add-LockTurn $pair
  $pair = $pair | ConvertTo-Json -Depth 8 | ConvertFrom-Json
  Test-That 'holds each of its flights by name and in order, and none of another run''s' {
    (@($pair.lock_turns | ForEach-Object { $_.flight }) -join ' ') -eq ($names -join ' ') -and (@($pair.lock_turns | ForEach-Object { $_.lock_turn.held_s }) -join ' ') -eq '40 41 42 43 44' -and
    $null -eq $pair.PSObject.Properties['lock_turn'] -and $pair.Verdict -eq 'paired'
  }
  $unflown = [pscustomobject]@{ Id = 'third'; Verdict = 'failed' }
  Add-LockTurn $unflown
  Test-That 'and a run nothing was flown for has none' { @($unflown.PSObject.Properties).Count -eq 2 }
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
