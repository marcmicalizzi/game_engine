#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/hdr-measure.ps1. Runs under CTest as `tools.hdr_measure`. No GPU, no window.

.DESCRIPTION
  The measurement script's arguments and its results folder, without a device:
  - the refusals (exit 2): an unknown format or view, a paper white of 0, -Width without -Height,
    and a results folder inside the repository;
  - a dry run's plan: every picture of every view, each with `--wait-quiet`, none with
    `--present-max-hz` (the default present ceiling always stands), every window borderless at
    the size asked, the linear radiance offscreen, the erg's own sky in the scene, a camera path a
    view, and a README that tells the owner what to toggle;
  - a run through stand-ins for engine-cli and engine-view (PowerShell scripts that write what the
    real ones would: the probe's report, the EXR, the code histogram and the benchmark), which
    checks the window's size comes from the probe, every histogram becomes a CSV, a format the
    display does not offer (the stand-in exits 3) is recorded and does not fail the run, and the
    README's table carries the distinct codes and the present timings;
  - the turn on the GPU (T525): over a lock file of the test's own (ENGINE_GPU_LOCK), a script that
    answers for the machine (ENGINE_MACHINE_LOOK) and the same stand-ins, each writing one line with
    whether the lock was held at that moment, the wait for quiet lies before the lock and everything
    drawn under one hold; `lock_turn` says so; a caller's hold is refused; and the lock goes back
    after a picture that failed and after an error.
  Every case works in its own folder under the system temp directory, a fresh GUID, removed after.

      pwsh tools/hdr-measure.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/MachineLock.psm1') -Force

$script = Join-Path $PSScriptRoot 'hdr-measure.ps1'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$root = Join-Path ([System.IO.Path]::GetTempPath()) ("engine-hdr-measure-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $root | Out-Null
# The caller's own settings are not this test's, and no case reads or takes the machine's own lock.
$callerEnvironment = @{}
foreach ($name in 'ENGINE_GPU_LOCK', 'ENGINE_GPU_LOCK_OWNER', 'ENGINE_GPU_LOCK_HOLDER', 'ENGINE_MACHINE_LOOK',
                  'HDR_MEASURE_TEST_LOOKS', 'HDR_MEASURE_TEST_LOG', 'HDR_MEASURE_TEST_BIN', 'HDR_MEASURE_TEST_FAULT') {
  $callerEnvironment[$name] = [Environment]::GetEnvironmentVariable($name)
  [Environment]::SetEnvironmentVariable($name, $null)
}
$env:ENGINE_GPU_LOCK = Join-Path $root 'gpu.lock'

function Check([bool]$condition, [string]$what) {
  $script:checks++
  if (-not (Confirm-TestChild $condition)) { $script:failures.Add((@($what) + @(Get-TestChildReport | ForEach-Object { "       $_" })) -join "`n") }
}

function Invoke-Measure([string[]]$arguments) {
  # From inside the case's own folder, so nothing a stand-in writes by a relative name can land in
  # the checkout CTest runs this from (a broken stand-in once wrote its arguments there as files).
  Push-Location $root
  try {
    $r = Invoke-TestScript $script @arguments
    return [pscustomobject]@{ Code = $r.Code; Text = $r.Out }
  } finally {
    Pop-Location
  }
}

try {
  # ---- refusals ---------------------------------------------------------------------------------
  $out = Join-Path $root 'refused'
  foreach ($case in @(
      @{ args = @('-Formats', 'hdr12'); says = 'Formats' },
      @{ args = @('-Views', 'noon-north'); says = 'Views' },
      @{ args = @('-PaperWhites', '0'); says = 'PaperWhites' },
      @{ args = @('-Width', '1280'); says = 'go together' },
      @{ args = @('-Seconds', '0'); says = 'Seconds' })) {
    $r = Invoke-Measure (@('-Out', $out, '-DryRun') + $case.args)
    Check ($r.Code -eq 2) "$($case.args -join ' ') exits 2 (got $($r.Code)): $($r.Text)"
    Check ($r.Text -match [regex]::Escape($case.says)) "$($case.args -join ' ') says '$($case.says)': $($r.Text)"
  }
  $inside = Join-Path $repo 'build/hdr-results'
  $r = Invoke-Measure @('-Out', $inside, '-DryRun')
  Check ($r.Code -eq 2 -and $r.Text -match 'inside the repository') "a results folder inside the repository is refused: $($r.Text)"
  Check (-not (Test-Path -LiteralPath $inside)) 'the refused folder was not created'

  # ---- a dry run's plan -------------------------------------------------------------------------
  $out = Join-Path $root 'dry'
  $r = Invoke-Measure @('-Out', $out, '-DryRun', '-Width', '1280', '-Height', '720', '-WaitQuiet', '60')
  Check ($r.Code -eq 0) "a dry run exits 0: $($r.Text)"
  $plan = Get-Content -LiteralPath (Join-Path $out 'plan.json') -Raw | ConvertFrom-Json
  $views = @('ramp', 'dusk-west', 'dusk-east', 'dawn-east', 'dawn-west', 'night-east', 'night-west')
  # Per view: sdr10 dither on and off, hdr10 at 100, 200, 300 and Windows' white, scrgb, linear.
  Check (@($plan.runs).Count -eq $views.Count * 8) "7 views x 8 pictures planned (got $(@($plan.runs).Count))"
  Check ($plan.dry_run -eq $true) 'the plan says it is a dry run'
  foreach ($run in $plan.runs) {
    $a = @($run.args)
    $what = "$($run.view)/$($run.name)"
    Check ($a -contains '--wait-quiet' -and $a[[array]::IndexOf($a, '--wait-quiet') + 1] -eq '5') "$what waits five seconds more at most for a quiet machine: the turn's wait is before the lock"
    Check (-not ($a -contains '--present-max-hz')) "$what never lifts the present ceiling"
    Check ($a -contains '--capture' -and $a -contains '--benchmark') "$what captures and times"
    Check ($a[[array]::IndexOf($a, '--width') + 1] -eq '1280' -and $a[[array]::IndexOf($a, '--height') + 1] -eq '720') "$what is 1280 x 720"
    if ($run.name -eq 'linear') {
      Check ($a -contains '--offscreen' -and -not ($a -contains '--windowed')) "$what is offscreen"
      Check ($run.capture -like '*.exr') "$what is an EXR"
    } else {
      Check ($a -contains '--windowed' -and $a -contains '--borderless') "$what is a borderless window"
    }
    if ($run.name -like 'sdr10-*') {
      Check ($run.capture -like '*.png' -and $a -contains 'light') "$what writes a PNG and its light"
    }
    if ($run.view -eq 'ramp') { Check ($a -contains 'ramp') "$what draws the ramp" }
    if ($run.view -like 'dusk-*') { Check ($a[[array]::IndexOf($a, '--time-of-day') + 1] -eq '18.75') "$what is at 18:45" }
    Check ((Split-Path (Split-Path $run.capture -Parent) -Leaf) -eq $run.view) "$what is captured in its view's folder"
  }
  $names = @($plan.runs | Where-Object { $_.view -eq 'ramp' } | ForEach-Object { $_.name })
  foreach ($n in @('sdr10-dither-on', 'sdr10-dither-off', 'hdr10-pw100', 'hdr10-pw200', 'hdr10-pw300', 'hdr10-pw-windows', 'scrgb', 'linear')) {
    Check ($names -contains $n) "the ramp has $n"
  }
  $scene = Get-Content -LiteralPath (Join-Path $out 'scenes/sky.json') -Raw | ConvertFrom-Json
  $erg = Get-Content -LiteralPath (Join-Path $repo 'content/test-scenes/desert-erg/scene.json') -Raw | ConvertFrom-Json
  Check ($scene.sky.latitude_deg -eq $erg.sky.latitude_deg -and $scene.sky.moon_age_days -eq $erg.sky.moon_age_days) "the scene's sky is the erg's"
  Check ($scene.terrain.size -eq 65) 'the scene is the small terrain'
  foreach ($v in $views) { Check (Test-Path -LiteralPath (Join-Path $out "paths/$v.json")) "a camera path for $v" }
  $path = Get-Content -LiteralPath (Join-Path $out 'paths/dusk-west.json') -Raw | ConvertFrom-Json
  Check ($path.keys[0].target[0] -lt 0 -and @($path.keys).Count -eq 2) 'west looks along -x, a still camera of two keys'
  $readme = Get-Content -LiteralPath (Join-Path $out 'README.md') -Raw
  Check ($readme -match 'Use HDR' -and $readme -match '10 bpc') 'the README says what the owner toggles'
  Check ($readme -match 'dry run') 'the README says nothing was drawn'
  Check (-not ($readme -match 'present-max-hz')) 'no command in the README lifts the present ceiling'

  # A subset of formats and paper whites is what is planned.
  $out = Join-Path $root 'subset'
  $r = Invoke-Measure @('-Out', $out, '-DryRun', '-Formats', 'hdr10', '-PaperWhites', '150', '-Views', 'night-east')
  $plan = Get-Content -LiteralPath (Join-Path $out 'plan.json') -Raw | ConvertFrom-Json
  $names = @($plan.runs | ForEach-Object { $_.name })
  Check (($names -join ',') -eq 'hdr10-pw150,hdr10-pw-windows,linear') "a subset plans only it (got $($names -join ','))"

  # With no lock kept, a picture's own wait keeps no card from anybody: it is -WaitQuiet, whole.
  $out = Join-Path $root 'no-lock'
  $r = Invoke-Measure @('-Out', $out, '-DryRun', '-NoLock', '-WaitQuiet', '60', '-Formats', 'scrgb', '-Views', 'ramp')
  $plan = Get-Content -LiteralPath (Join-Path $out 'plan.json') -Raw | ConvertFrom-Json
  $waits = @($plan.runs | ForEach-Object { $a = @($_.args); $a[[array]::IndexOf($a, '--wait-quiet') + 1] })
  Check (($waits -join ',') -eq '60,60') "with -NoLock each picture waits up to -WaitQuiet (got $($waits -join ','))"

  # ---- a run through stand-ins ------------------------------------------------------------------
  $bin = Join-Path $root 'bin'
  New-Item -ItemType Directory -Force -Path $bin | Out-Null
  $cli = Join-Path $bin 'engine-cli.ps1'
  @'
[string[]]$a = @($args | ForEach-Object { "$_" })
$report = $a[[array]::IndexOf($a, '--report') + 1]
$result = @{ available = $true; outputs = @(
    @{ name = '\\.\DISPLAY1'; adapter = 'stand-in'; desktop = @(0, 0, 800, 450); bits_per_color = 10
       color_space = 'rgb_full_g2084_none_p2020'; hdr = $true; min_luminance = 0.0001; max_luminance = 1015
       max_full_frame_luminance = 658; sdr_white_nits = 280; surfaces = @() }) }
@{ tool = 'engine-cli'; method = 'gpu.displays'; result = $result } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $report
exit 0
'@ | Set-Content -LiteralPath $cli -Encoding utf8
  $view = Join-Path $bin 'engine-view.ps1'
  @'
[string[]]$a = @($args | ForEach-Object { "$_" })
[string]$capture = $a[[array]::IndexOf($a, '--capture') + 1]
[string]$bench = $a[[array]::IndexOf($a, '--benchmark') + 1]
[string]$format = $a[[array]::IndexOf($a, '--present-format') + 1]
if ($format -eq $env:HDR_MEASURE_TEST_UNOFFERED) { Write-Output "not offered"; exit 3 }
$stem = $capture -replace '\.(png|exr)$', ''
if ($capture -like '*.png') { Set-Content -LiteralPath $capture -Value 'png' }
Set-Content -LiteralPath "$stem.exr" -Value 'exr'
$counts = @(@(5, 0, 3), @(0, 8, 0), @(1, 1, 6))
@{ format = 'engine.renderer.codes.v1'; domain = 'pq'; bits = 10; distinct = @(2, 1, 3); min = @(0, 1, 0); max = @(2, 1, 2); counts = $counts } |
  ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$stem.codes.json"
Set-Content -LiteralPath $bench -Value @('{"frame":0}', '{"presentation":{"present_ms":{"p50":1.25,"p95":2.5}}}')
Write-Output ($args -join ' ')
exit 0
'@ | Set-Content -LiteralPath $view -Encoding utf8
  $out = Join-Path $root 'stand-in'
  $env:HDR_MEASURE_TEST_UNOFFERED = 'scrgb'
  try {
    $r = Invoke-Measure @('-Out', $out, '-NoLock', '-EngineView', $view, '-EngineCli', $cli,
      '-Views', 'ramp,dusk-west', '-WaitQuiet', '0')
  } finally {
    Remove-Item Env:HDR_MEASURE_TEST_UNOFFERED -ErrorAction SilentlyContinue
  }
  Check ($r.Code -eq 0) "a run through the stand-ins exits 0, an unoffered format and all: $($r.Text)"
  if ($r.Code -ne 0) { throw "the stand-in run failed: $($r.Text)" }
  $plan = Get-Content -LiteralPath (Join-Path $out 'plan.json') -Raw | ConvertFrom-Json
  Check ($plan.width -eq 800 -and $plan.height -eq 450 -and $plan.hdr_on -eq $true -and $plan.peak_nits -eq 1015) 'the window and the peak are the probe''s'
  Check (Test-Path -LiteralPath (Join-Path $out 'displays.json')) 'the probe''s report is kept'
  $csv = Get-Content -LiteralPath (Join-Path $out 'ramp/hdr10-pw200.histogram.csv')
  Check ($csv[0] -eq 'code,r,g,b' -and $csv.Count -eq 4 -and $csv[1] -eq '0,5,0,1') "a histogram becomes a CSV (got $($csv -join ' | '))"
  Check (Test-Path -LiteralPath (Join-Path $out 'dusk-west/sdr10-dither-on.png')) 'an SDR picture has its PNG'
  Check (Test-Path -LiteralPath (Join-Path $out 'dusk-west/sdr10-dither-on.histogram.csv')) 'and its light''s histogram'
  $readme = Get-Content -LiteralPath (Join-Path $out 'README.md') -Raw
  Check ($readme -match '\| ramp \| \[scrgb\.exr\]\(ramp/scrgb\.exr\) \| not offered \|') "the unoffered scRGB is recorded: $readme"
  Check ($readme -match '2/1/3 \(pq, 10 bits\)') 'the README carries the distinct codes'
  Check ($readme -match 'present_ms 1\.25/2\.5') 'the README carries the present timings'
  Check ($readme -match 'HDR is \*\*on\*\*') 'the README says what the probe found'
  Check ($null -eq $plan.PSObject.Properties['lock_turn'] -and $readme -notmatch 'turn on the GPU') 'and with -NoLock no turn is recorded: none was taken'

  # ---- the turn on the GPU (T525) ---------------------------------------------------------------
  # Every stand-in says where the lock is as it runs: free, held (by the process the environment
  # names, which is this run's), or another's.
  $state = @'
$state = if (-not (Test-Path -LiteralPath $env:ENGINE_GPU_LOCK)) { 'free' }
  elseif ((Get-Content -LiteralPath $env:ENGINE_GPU_LOCK -Raw | ConvertFrom-Json).pid -eq $env:ENGINE_GPU_LOCK_HOLDER) { 'held' }
  else { 'other' }
'@
  # A look takes the list's first line and leaves the last one standing.
  $lookStub = Join-Path $bin 'look.ps1'
  @($state, @'
$looks = @(Get-Content -LiteralPath $env:HDR_MEASURE_TEST_LOOKS)
if ($looks.Count -gt 1) { $looks[1..($looks.Count - 1)] | Set-Content -LiteralPath $env:HDR_MEASURE_TEST_LOOKS }
"look $state" | Add-Content -LiteralPath $env:HDR_MEASURE_TEST_LOG
$looks[0]
'@) | Set-Content -LiteralPath $lookStub -Encoding utf8
  $cliLogged = Join-Path $bin 'cli-logged.ps1'
  @($state, @'
"probe $state" | Add-Content -LiteralPath $env:HDR_MEASURE_TEST_LOG
if ($env:HDR_MEASURE_TEST_FAULT -eq 'throw') { throw 'the stand-in does not start' }
& (Join-Path $env:HDR_MEASURE_TEST_BIN 'engine-cli.ps1') @args
exit 0
'@) | Set-Content -LiteralPath $cliLogged -Encoding utf8
  $viewLogged = Join-Path $bin 'view-logged.ps1'
  @($state, @'
"fly $state $($args -join ' ')" | Add-Content -LiteralPath $env:HDR_MEASURE_TEST_LOG
if ($env:HDR_MEASURE_TEST_FAULT -eq 'exit') { exit 5 }
& (Join-Path $env:HDR_MEASURE_TEST_BIN 'engine-view.ps1') @args
exit $LASTEXITCODE
'@) | Set-Content -LiteralPath $viewLogged -Encoding utf8
  $env:HDR_MEASURE_TEST_BIN = $bin
  $env:ENGINE_MACHINE_LOOK = $lookStub
  $quiet = '1.5, 2'
  $busy = '64.0, 2'
  # A case's own lock, answers and log; three pictures: two of hdr10 and the linear radiance.
  function Start-Turn([string]$name, [string[]]$looks, [string]$fault = '') {
    $env:ENGINE_GPU_LOCK = Join-Path $root "$name.lock"
    $env:HDR_MEASURE_TEST_LOOKS = Join-Path $root "$name.looks"
    $env:HDR_MEASURE_TEST_LOG = Join-Path $root "$name.log"
    $env:HDR_MEASURE_TEST_FAULT = $fault
    $looks | Set-Content -LiteralPath $env:HDR_MEASURE_TEST_LOOKS
  }
  function Invoke-Turn([string]$name, [string[]]$more) {
    return (Invoke-Measure (@('-Out', (Join-Path $root $name), '-EngineView', $viewLogged, '-EngineCli', $cliLogged,
          '-Formats', 'hdr10', '-PaperWhites', '150', '-Views', 'ramp') + $more))
  }
  function Get-Log {
    if (-not (Test-Path -LiteralPath $env:HDR_MEASURE_TEST_LOG)) { return @() }
    return @(Get-Content -LiteralPath $env:HDR_MEASURE_TEST_LOG)
  }
  function Get-Steps { return (@(Get-Log | ForEach-Object { ($_ -split ' ')[0..1] -join ' ' }) -join '; ') }
  function Test-LockFile { return (Test-Path -LiteralPath $env:ENGINE_GPU_LOCK) }

  Start-Turn 'turn' @($busy, $quiet)
  $r = Invoke-Turn 'turn' @('-WaitQuiet', '120')
  $steps = Get-Steps
  Check ($r.Code -eq 0) "a measurement in its own turn exits 0: $($r.Text)"
  Check ($steps -eq 'look free; look free; look held; probe held; fly held; fly held; fly held') "the wait is made with no lock held and the probe and every picture under one hold (got $steps)"
  Check (-not (Test-LockFile)) 'and the lock is given back'
  $flown = @(Get-Log | Where-Object { $_ -like 'fly *' })
  Check (@($flown | Where-Object { $_ -match '--wait-quiet 5( |$)' }).Count -eq 3) "no picture is given the wait: $($flown -join ' | ')"
  $plan = Get-Content -LiteralPath (Join-Path $root 'turn/plan.json') -Raw | ConvertFrom-Json
  Check ($plan.lock_turn.held_by -eq 'this run' -and $plan.lock_turn.waited_quiet_s -ge 4.9 -and $plan.lock_turn.wait_quiet_limit_s -eq 120 -and
    $plan.lock_turn.looks -eq 3 -and $null -ne $plan.lock_turn.held_s -and $null -ne $plan.lock_turn.waited_lock_s) "plan.json says what the turn waited and held: $($plan.lock_turn)"
  Check (@($plan.runs).Count -eq 3 -and $plan.format -eq 'engine.hdr-measure.v1' -and $plan.width -eq 800 -and @($plan.runs[0].args) -contains '--benchmark') 'and holds everything it held before'
  $readme = Get-Content -LiteralPath (Join-Path $root 'turn/README.md') -Raw
  Check ($readme -match 'The measurement waited \d+\.\d s for a quiet machine \(limit 120 s\)' -and $readme -match '## The commands') 'the README says it in words, after the rest'

  $script:inside = $null
  foreach ($more in @(@(), @('-NoLock'))) {
    $name = "wrapped$($more -join '')"
    Start-Turn $name @($quiet)
    Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock { $script:inside = Invoke-Turn $name $more }
    $steps = Get-Steps
    Check ($inside.Code -eq 2 -and $inside.Text -match 'without tools/gpu-lock\.ps1 run' -and $inside.Text -match 'round the whole measurement' -and $inside.Text -match '-WaitQuiet 0') "inside a caller's hold it refuses $($more -join ' '): $($inside.Text)"
    Check ($steps -eq '' -and -not (Test-Path -LiteralPath (Join-Path $root $name))) "and nothing is looked at or made or drawn (got $steps)"
  }
  Start-Turn 'under' @($quiet)
  Invoke-WithMachineLock -Kind gpu -Purpose 'a wrapper' -ScriptBlock {
    $script:inside = Invoke-Turn 'under' @('-WaitQuiet', '0')
    $script:stillThere = Test-LockFile
  }
  $steps = Get-Steps
  Check ($inside.Code -eq 0 -and $stillThere -and $steps -eq 'probe held; fly held; fly held; fly held') "with -WaitQuiet 0 it measures under that hold and leaves it (got $steps): $($inside.Text)"
  $plan = Get-Content -LiteralPath (Join-Path $root 'under/plan.json') -Raw | ConvertFrom-Json
  Check ($plan.lock_turn.held_by -eq 'the caller' -and $plan.lock_turn.held_s -eq 0) 'and the hold is counted as the caller''s'

  Start-Turn 'failed' @($quiet) 'exit'
  $r = Invoke-Turn 'failed' @('-WaitQuiet', '120')
  Check ($r.Code -eq 1 -and -not (Test-LockFile)) "a picture that fails exits 1 and the lock is given back: $($r.Text)"
  $plan = Get-Content -LiteralPath (Join-Path $root 'failed/plan.json') -Raw | ConvertFrom-Json
  Check ($plan.lock_turn.held_by -eq 'this run') 'with its turn recorded all the same'
  Start-Turn 'thrown' @($quiet) 'throw'
  $r = Invoke-Turn 'thrown' @('-WaitQuiet', '120')
  $steps = Get-Steps
  Check ($r.Code -eq 1 -and $steps -eq 'look free; look held; probe held' -and -not (Test-LockFile)) "an error in the middle of it gives the lock back too (got $steps)"
  Check $true 'no child was lost after the last check above'
} finally {
  foreach ($name in $callerEnvironment.Keys) { [Environment]::SetEnvironmentVariable($name, $callerEnvironment[$name]) }
  if ($KeepTemp) { Write-Host "kept $root" } else { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
}

if ($failures.Count -gt 0) {
  foreach ($f in $failures) { Write-Host "FAIL: $f" -ForegroundColor Red }
  Write-Host "hdr-measure.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "hdr-measure.Tests: all $checks checks passed"
exit 0
