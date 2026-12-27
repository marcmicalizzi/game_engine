#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/static-town.ps1. Runs under CTest as `tools.static_town`. No GPU, no lock, no
  engine program: stand-ins write what the real ones would.

.DESCRIPTION
  - the refusals (exit 2), a kit folder inside the repository among them;
  - a dry run's plan: every view offscreen with absolute roots, the memory report in the first alone
    and the startup trace in the others alone;
  - a run through stand-ins: the kit, then the build, then the loads, the record's figures taken from
    the right fields, the median of an odd count and an even one, and the machine's state taken from
    both sides of a load;
  - a run through a lock tool that names no holder to its command: the script starts itself once;
  - a summary that lacks a figure, and a program that fails, each exit 1 and leave no record.
  Every case works in its own folder under the system temp directory, a fresh GUID, removed after.

      pwsh tools/static-town.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force

$script = Join-Path $PSScriptRoot 'static-town.ps1'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$root = Join-Path ([System.IO.Path]::GetTempPath()) ("engine-static-town-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $root | Out-Null

function Check([bool]$condition, [string]$what) {
  $script:checks++
  if (-not (Confirm-TestChild $condition)) { $script:failures.Add((@($what) + @(Get-TestChildReport | ForEach-Object { "       $_" })) -join "`n") }
}

function Invoke-Town([string[]]$arguments) {
  Push-Location $root
  try {
    $r = Invoke-TestScript $script @arguments
    return [pscustomobject]@{ Code = $r.Code; Text = $r.Out }
  } finally {
    Pop-Location
  }
}

function Get-After([string[]]$arguments, [string]$flag) {
  $at = [array]::IndexOf($arguments, $flag)
  if ($at -lt 0) { return $null }
  return $arguments[$at + 1]
}

try {
  # ---- refusals ---------------------------------------------------------------------------------
  $out = Join-Path $root 'refused'
  foreach ($case in @(
      @{ args = @('-Meshes', '0'); says = 'Meshes' },
      @{ args = @('-Setting', 'village'); says = 'Setting' },
      @{ args = @('-PictureSide', '100'); says = 'PictureSide' },
      @{ args = @('-Seed', '4294967296'); says = 'Seed' },
      @{ args = @('-Loads', '0'); says = 'Loads' },
      @{ args = @('-Stage', 'some'); says = 'Stage' })) {
    $r = Invoke-Town (@('-Out', $out, '-DryRun') + $case.args)
    Check ($r.Code -eq 2 -and $r.Text -match $case.says) "$($case.args -join ' ') exits 2 and names it (got $($r.Code)): $($r.Text)"
  }
  $inside = Join-Path $repo 'build/town-kit'
  $r = Invoke-Town @('-Out', $inside, '-DryRun')
  Check ($r.Code -eq 2 -and $r.Text -match 'inside the repository') "a kit inside the repository is refused: $($r.Text)"
  Check (-not (Test-Path -LiteralPath $inside)) 'the refused folder was not made'

  # ---- a dry run's plan -------------------------------------------------------------------------
  $out = Join-Path $root 'dry'
  $results = Join-Path $out 'results'
  $r = Invoke-Town @('-Out', $out, '-Results', $results, '-DryRun', '-Meshes', '12', '-Loads', '2', '-WaitQuiet', '5')
  Check ($r.Code -eq 0) "a dry run exits 0: $($r.Text)"
  $plan = Get-Content -LiteralPath (Join-Path $results 'plan.json') -Raw | ConvertFrom-Json
  Check ((@($plan.kit) -join ' ') -eq "town-kit $out --meshes 12 --seed 433 --setting ceiling --picture-side 256") "the kit's command (got $(@($plan.kit) -join ' '))"
  Check (@($plan.build)[0] -eq 'build-all' -and @($plan.build) -contains '--cache') 'the build fills the cache'
  Check ((@($plan.views | ForEach-Object { $_.name }) -join ',') -eq 'memory,load-1,load-2') 'the memory run is first, then the timed ones'
  foreach ($view in $plan.views) {
    [string[]]$a = @($view.args)
    Check ($a -contains '--offscreen') "$($view.name) opens no window"
    Check ([IO.Path]::IsPathRooted((Get-After $a '--ddc')) -and [IO.Path]::IsPathRooted((Get-After $a '--materials'))) "$($view.name) names absolute roots"
    Check ((Get-After $a '--ddc') -eq (Get-After @($plan.build) '--ddc')) "$($view.name) reads the cache the build filled"
    Check ((Get-After $a '--audio') -eq 'off') "$($view.name) opens no audio device"
    Check (($a -contains '--memory-report') -eq ($view.name -eq 'memory')) "$($view.name): the memory report is the memory run's alone"
    Check (($a -contains '--startup-trace') -eq ($view.name -ne 'memory')) "$($view.name): the trace is a timed run's alone"
    Check (-not ($a -contains '--page-budget-pct')) "$($view.name) loads the geometry whole unasked"
  }
  $results = Join-Path $out 'streamed'
  $r = Invoke-Town @('-Out', $out, '-Results', $results, '-DryRun', '-PageBudgetPct', '25')
  $plan = Get-Content -LiteralPath (Join-Path $results 'plan.json') -Raw | ConvertFrom-Json
  foreach ($view in $plan.views) {
    Check ((Get-After @($view.args) '--page-budget-pct') -eq '25') "$($view.name) streams at the budget asked"
  }
  foreach ($case in @(@{ setting = 'ceiling'; kit = '--meshes 4000 --seed 433 --setting ceiling --picture-side 256' },
      @{ setting = 'town'; kit = '--meshes 150 --seed 433 --setting town --picture-side 2048' })) {
    $results = Join-Path $out $case.setting
    $r = Invoke-Town @('-Out', $out, '-Results', $results, '-DryRun', '-Setting', $case.setting)
    $plan = Get-Content -LiteralPath (Join-Path $results 'plan.json') -Raw | ConvertFrom-Json
    Check ((@($plan.kit) -join ' ') -eq "town-kit $out $($case.kit)") "the $($case.setting)'s own count and picture side (got $(@($plan.kit) -join ' '))"
  }

  # ---- a run through stand-ins ------------------------------------------------------------------
  $bin = Join-Path $root 'bin'
  New-Item -ItemType Directory -Force -Path $bin | Out-Null
  $content = Join-Path $bin 'engine-content.ps1'
  @'
[string[]]$a = @($args | ForEach-Object { "$_" })
Add-Content -LiteralPath $env:STATIC_TOWN_TEST_CALLS -Value $a[0]
if ($a[0] -eq 'town-kit') {
  $record = @{ complete = $true; meshes = [int]$a[3]; seed = [int]$a[5]; triangles = 1234; hash = 'abc' }
  $record.setting = $a[7]
  $record.picture_side = [int]$a[9]
  $record | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $a[1] 'kit.json')
  $record.kept = [bool]$env:STATIC_TOWN_TEST_KEPT
  Write-Output ($record | ConvertTo-Json -Compress)
  exit 0
}
if ($env:STATIC_TOWN_TEST_BUILD_FAILS) { exit 1 }
Write-Output '{"status":"built"}'
Write-Output '{"built":13,"skipped":0,"failed":0,"seconds":1.5}'
exit 0
'@ | Set-Content -LiteralPath $content -Encoding utf8
  $viewer = Join-Path $bin 'engine-view.ps1'
  @'
[string[]]$a = @($args | ForEach-Object { "$_" })
[string]$bench = $a[[array]::IndexOf($a, '--benchmark') + 1]
$name = [IO.Path]::GetFileNameWithoutExtension($bench)
Add-Content -LiteralPath $env:STATIC_TOWN_TEST_CALLS -Value $name
# Each run's samples say whose they are, and one run may be the busy one.
$summary = @{ device = 'stand-in'; quiet = ($name -ne $env:STATIC_TOWN_TEST_BUSY)
  machine_state = @{ start = "$name start"; 'end' = "$name end" }; load = @{ meshes = 13 } }
if ($name -eq 'memory') {
  $place = @{ device_total_mib = 77.5; geometry_mib = 40 }
  if ($env:STATIC_TOWN_TEST_NO_PLACE) { $place = @{ geometry_mib = 40 } }
  $summary.memory = @{
    uploaded = @{ process = @{ commit_mib = 900; peak_commit_mib = 950 } }
    'exit' = @{ process = @{ commit_mib = 600; peak_commit_mib = 1000 }; place = $place
              owners = @(@{ name = 'engine heap'; committed_mib = 5 }, @{ name = 'device-local blocks'; committed_mib = 128 }) }
  }
} else {
  $slow = @{ 'load-1' = 300; 'load-2' = 100; 'load-3' = 200 }[$name]
  $summary.startup = @{ milestones = @(@{ name = 'main'; ms = 10 }, @{ name = 'device'; ms = 20 },
      @{ name = 'scene_loaded'; ms = 50 }, @{ name = 'gpu_scene'; ms = 10 + $slow }) }
}
Set-Content -LiteralPath $bench -Value @('{"frame":0}', ($summary | ConvertTo-Json -Depth 8 -Compress))
exit 0
'@ | Set-Content -LiteralPath $viewer -Encoding utf8

  # The script beside a lock tool that takes no lock and says nothing of a holder to its command,
  # which is what the real one does where the lock's folder is missing. It counts itself among the
  # calls, and refuses the third: a script that starts itself again and again ends here.
  $tree = Join-Path $root 'tree/tools'
  New-Item -ItemType Directory -Force -Path $tree | Out-Null
  Copy-Item -LiteralPath $script -Destination $tree
  Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'lib') -Destination $tree -Recurse
  @'
param([Parameter(Position = 0)][string]$Action, [string]$Purpose, [string]$Exec)
Add-Content -LiteralPath $env:STATIC_TOWN_TEST_CALLS -Value 'lock'
if (@(Get-Content -LiteralPath $env:STATIC_TOWN_TEST_CALLS | Where-Object { $_ -eq 'lock' }).Count -gt 2) { exit 9 }
# test-child: direct, since this is the stand-in lock tool's own text.
& pwsh -NoProfile -Command $Exec
exit $LASTEXITCODE
'@ | Set-Content -LiteralPath (Join-Path $tree 'gpu-lock.ps1') -Encoding utf8

  function Invoke-StandIn([string]$name, [string]$loads, [switch]$Locked) {
    $folder = Join-Path $root $name
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    $env:STATIC_TOWN_TEST_CALLS = Join-Path $folder 'calls.txt'
    $arguments = @('-Out', $folder, '-Results', (Join-Path $folder 'results'), '-Meshes', '12', '-Loads', $loads,
      '-WaitQuiet', '0', '-EngineContent', $content, '-EngineView', $viewer)
    if ($Locked) {
      $held = $env:ENGINE_GPU_LOCK_HOLDER
      Remove-Item Env:ENGINE_GPU_LOCK_HOLDER -ErrorAction SilentlyContinue
      try { $ran = Invoke-TestScript (Join-Path $tree 'static-town.ps1') @arguments }
      finally { if ($held) { $env:ENGINE_GPU_LOCK_HOLDER = $held } }
      $r = [pscustomobject]@{ Code = $ran.Code; Text = $ran.Out }
    } else {
      $r = Invoke-Town ($arguments + '-NoLock')
    }
    $file = Join-Path $folder 'results/result.json'
    $record = $null
    if (Test-Path -LiteralPath $file) { $record = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json }
    return [pscustomobject]@{ Code = $r.Code; Text = $r.Text; Record = $record
      Calls = (@(Get-Content -LiteralPath $env:STATIC_TOWN_TEST_CALLS) -join ',') }
  }
  try {
    $r = Invoke-StandIn 'three' '3'
    Check ($r.Code -eq 0 -and $null -ne $r.Record) "a run through the stand-ins exits 0 with a record: $($r.Text)"
    if ($null -eq $r.Record) { throw "no record: $($r.Text)" }
    Check ($r.Calls -eq 'town-kit,build-all,memory,load-1,load-2,load-3') "the order is the kit, the build, the loads (got $($r.Calls))"
    Check ($r.Record.load_ms_median -eq 200) "the median of 300, 100 and 200 (got $($r.Record.load_ms_median))"
    Check ($r.Record.loads[0].load_ms -eq 300 -and $r.Record.loads[0].scene_loaded_ms -eq 40) 'a load is counted from main'
    Check ($r.Record.memory.peak_commit_mib -eq 1000) "the peak commit is the exit's (got $($r.Record.memory.peak_commit_mib))"
    Check ($r.Record.memory.scene_device_mib -eq 77.5 -and $r.Record.memory.device_blocks_mib -eq 128) 'the device bytes are the place''s and the allocator''s'
    Check ($r.Record.kit.triangles -eq 1234 -and $r.Record.build.built -eq 13) 'the kit''s and the build''s own words are kept'
    Check ($r.Record.loads_are -eq 'second starts' -and $r.Record.kit_kept -eq $false) "it says what the loads are and that the kit was written (got $($r.Record.loads_are), $($r.Record.kit_kept))"
    $states = (@($r.Record.loads | ForEach-Object { "$($_.state_before)|$($_.state_after)" }) -join ',')
    Check ($states -eq 'memory end|load-1 start,load-1 end|load-2 start,load-2 end|load-3 start') "a load's states are the end of the run before it and its own start (got $states)"
    Check (@($r.Record.loads | Where-Object { $_.quiet }).Count -eq 3 -and $r.Text -match '3 quiet') 'every load beside quiet runs is quiet'
    $env:STATIC_TOWN_TEST_KEPT = '1'
    $r = Invoke-StandIn 'two' '2'
    Remove-Item Env:STATIC_TOWN_TEST_KEPT
    Check ($r.Record.load_ms_median -eq 200) "the median of 300 and 100 (got $($r.Record.load_ms_median))"
    Check ($r.Record.kit_kept -eq $true) 'a kit that was there already is said to be'

    # One busy run: the load that ends in it and the load that starts from it are both not quiet.
    foreach ($case in @(@{ busy = 'load-1'; quiet = 'False,False,True' }, @{ busy = 'memory'; quiet = 'False,True,True' })) {
      $env:STATIC_TOWN_TEST_BUSY = $case.busy
      $r = Invoke-StandIn "busy-$($case.busy)" '3'
      Remove-Item Env:STATIC_TOWN_TEST_BUSY
      $quiet = (@($r.Record.loads | ForEach-Object { "$($_.quiet)" }) -join ',')
      Check ($quiet -eq $case.quiet) "beside a busy $($case.busy) the loads' quiet is $($case.quiet) (got $quiet)"
    }

    $r = Invoke-StandIn 'locked' '1' -Locked
    Check ($r.Calls -eq 'town-kit,build-all,lock,memory,load-1') "under the lock tool the script starts itself once (got $($r.Calls))"
    Check ($r.Code -eq 0 -and $null -ne $r.Record) "and leaves its record (got $($r.Code)): $($r.Text)"

    $env:STATIC_TOWN_TEST_NO_PLACE = '1'
    $r = Invoke-StandIn 'lacking' '1'
    Check ($r.Code -eq 1 -and $null -eq $r.Record -and $r.Text -match 'device_total_mib') "a missing figure stops it and is named (got $($r.Code)): $($r.Text)"
    Remove-Item Env:STATIC_TOWN_TEST_NO_PLACE

    $env:STATIC_TOWN_TEST_BUILD_FAILS = '1'
    $r = Invoke-StandIn 'failing' '1'
    Check ($r.Code -eq 1 -and $r.Calls -eq 'town-kit,build-all') "a failed build loads nothing (got $($r.Code), $($r.Calls))"
  } finally {
    foreach ($name in @('CALLS', 'NO_PLACE', 'BUILD_FAILS', 'BUSY', 'KEPT')) {
      Remove-Item "Env:STATIC_TOWN_TEST_$name" -ErrorAction SilentlyContinue
    }
  }
  Check $true 'no child was lost after the last check above'
} finally {
  if ($KeepTemp) { Write-Host "kept $root" } else { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
}

if ($failures.Count -gt 0) {
  foreach ($f in $failures) { Write-Host "FAIL: $f" -ForegroundColor Red }
  Write-Host "static-town.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "static-town.Tests: all $checks checks passed"
exit 0
