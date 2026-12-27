#!/usr/bin/env pwsh
<#
.SYNOPSIS
  What a town of static meshes costs to load: time, peak commit and standing device bytes
  (docs/experiments/static-town.md; roadmap W433).

.DESCRIPTION
  tools/static-town.ps1 [-Setting ceiling|town] [-Meshes <n>] [-Seed 433] [-PictureSide <n>]
                        [-Out <dir>] [-Preset msvc-release] [-Bin <dir>]
                        [-Ddc <dir>] [-Materials <dir>] [-Loads 3] [-Frames 60]
                        [-Width 3840 -Height 2160] [-Raster rt] [-Shadows rt] [-Jobs <n>]
                        [-PageBudgetPct <n>]
                        [-WaitQuiet 300] [-Stage all|loads] [-NoLock] [-DryRun]
                        [-EngineContent <exe>] [-EngineView <exe>]

  -Setting ceiling, the default, is 4,000 distinct meshes placed once each, with pictures of 256
  texels a side; -Setting town is a town's shape, 150 meshes placed 5,010 times, with pictures of
  2,048. -Meshes and -PictureSide ask for others.

  1. **The kit**: `engine-content town-kit <out>`, which leaves a whole kit of the same setting,
     count, seed and picture side as it is.
  2. **The content build**: `engine-content build-all <out>/manifest.json --cache --ddc <ddc>`, which
     skips what the cache has. Neither takes the GPU lock: they open no device.
  3. **The loads**, all offscreen, under one `tools/gpu-lock.ps1 run` (-NoLock leaves it out):
     - one with `--memory-report`: the commit, its peak, and what the scene holds on the device;
     - then -Loads of them with `--startup-trace`: the milestones. The memory report logs every large
       block with its stack, so it is never on in a run that is timed. The memory run goes first,
       so the timed ones find the pipelines cached and the containers read once already: what they
       time is a second start, not a first after a reboot.
  4. **result.json** in the results folder: the kit's record, the build's counts, the memory run's
     figures, every timed load's milestones with the median, and the machine's state round each load.

  **The states bracket a load.** engine-view waits for a quiet machine, and samples it, after its
  scene is loaded: `--wait-quiet`, `quiet` and `machine_state` are the flight's that follows. So a
  load's `state_before` is the end of the run before it (the memory run's for the first), its
  `state_after` the start of its own flight, and it counts as quiet only when both runs say quiet.

  The load's time is the `gpu_scene` milestone less `main`: from the program's first line to the
  scene on the device. A path flight records no `first_frame`, so the first picture is not in it.

  -Out defaults to `town-kit\<setting>-<meshes>-<seed>` in the local folder (docs/ci/machine-paths.md) and is
  refused inside the repository: a kit is hundreds of megabytes and is never committed. -Ddc defaults
  to `<out>\ddc`, a root of the kit's own, so deleting the folder deletes all of it. Each run of the
  script writes a results folder of its own, `<out>\results\<time>`.

  -PageBudgetPct streams the geometry (`--page-budget-pct`), that share of the scene's page bytes the
  most the device holds; 0, the default, loads it whole.

  -Stage loads skips steps 1 and 2 (their folders are there); it is what the script runs itself as
  under the lock. -DryRun writes `plan.json` and runs nothing. -EngineContent and -EngineView name
  other executables (the stand-ins of tools/static-town.Tests.ps1).

  Exit codes: 0 recorded; 1 a step failed or its output lacks a figure; 2 usage.
#>
[CmdletBinding()]
param(
  [string]$Setting = 'ceiling',
  [int]$Meshes = 0,
  [long]$Seed = 433,
  [int]$PictureSide = 0,
  [string]$Out = '',
  [string]$Preset = 'msvc-release',
  [string]$Bin = '',
  [string]$Ddc = '',
  [string]$Materials = '',
  [int]$Loads = 3,
  [int]$Frames = 60,
  [int]$Width = 3840,
  [int]$Height = 2160,
  [string]$Raster = 'rt',
  [string]$Shadows = 'rt',
  [int]$Jobs = 0,
  [int]$PageBudgetPct = 0,
  [int]$WaitQuiet = 300,
  [string]$Stage = 'all',
  [string]$Results = '',
  [switch]$NoLock,
  [switch]$DryRun,
  [string]$EngineContent = '',
  [string]$EngineView = ''
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Import-Module (Join-Path $PSScriptRoot 'lib/LocalRoot.psm1') -Force

function Stop-Usage([string]$message) {
  [Console]::Error.WriteLine("static-town: $message")
  exit 2
}
function Stop-Failed([string]$message) {
  [Console]::Error.WriteLine("static-town: $message")
  exit 1
}

# ---- the arguments ------------------------------------------------------------------------------
if (@('ceiling', 'town') -notcontains $Setting) { Stop-Usage "-Setting takes ceiling or town, not '$Setting'" }
$Setting = $Setting.ToLowerInvariant()
if (-not $PSBoundParameters.ContainsKey('Meshes')) { $Meshes = if ($Setting -eq 'town') { 150 } else { 4000 } }
if (-not $PSBoundParameters.ContainsKey('PictureSide')) { $PictureSide = if ($Setting -eq 'town') { 2048 } else { 256 } }
if ($Meshes -lt 1) { Stop-Usage "-Meshes is at least 1, not $Meshes" }
if ($PictureSide -lt 16 -or $PictureSide -gt 4096 -or ($PictureSide -band ($PictureSide - 1)) -ne 0) {
  Stop-Usage "-PictureSide is a power of two from 16 to 4096, not $PictureSide"
}
if ($Seed -lt 0 -or $Seed -gt [uint32]::MaxValue) { Stop-Usage "-Seed is an unsigned 32-bit number, not $Seed" }
if ($Loads -lt 1) { Stop-Usage "-Loads is at least 1, not $Loads" }
if ($Frames -lt 1) { Stop-Usage "-Frames is at least 1, not $Frames" }
if ($Width -lt 1 -or $Height -lt 1) { Stop-Usage '-Width and -Height are pixels' }
if ($Jobs -lt 0) { Stop-Usage "-Jobs is a count, not $Jobs" }
if ($PageBudgetPct -lt 0 -or $PageBudgetPct -gt 100) { Stop-Usage "-PageBudgetPct is 0 to 100, not $PageBudgetPct" }
if ($WaitQuiet -lt 0) { Stop-Usage "-WaitQuiet is seconds, not $WaitQuiet" }
if (@('all', 'loads') -notcontains $Stage) { Stop-Usage "-Stage takes all or loads, not '$Stage'" }

if (-not $Out) { $Out = Join-Path (Get-EngineLocalRoot) "town-kit/$Setting-$Meshes-$Seed" }
$Out = [IO.Path]::GetFullPath($Out).TrimEnd('\', '/')
if (-not $Ddc) { $Ddc = Join-Path $Out 'ddc' }
$Ddc = [IO.Path]::GetFullPath($Ddc)
if (-not $Materials) { $Materials = Join-Path $repo 'content/materials' }
$Materials = [IO.Path]::GetFullPath($Materials)
if (-not $Results) { $Results = Join-Path $Out "results/$((Get-Date).ToString('yyyyMMdd-HHmmss'))" }
$Results = [IO.Path]::GetFullPath($Results)
$inside = [IO.Path]::GetFullPath($repo).TrimEnd('\', '/')
foreach ($folder in @($Out, $Results)) {
  if ($folder.Equals($inside, [StringComparison]::OrdinalIgnoreCase) -or
      $folder.StartsWith($inside + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    Stop-Usage "$folder is inside the repository; a kit is never committed (docs/content-generation.md)"
  }
}
if (-not $Bin) { $Bin = Join-Path $repo "build/$Preset/bin" }
$Bin = [IO.Path]::GetFullPath($Bin)
$exe = if ($IsWindows) { '.exe' } else { '' }
if (-not $EngineContent) { $EngineContent = Join-Path $Bin "engine-content$exe" }
if (-not $EngineView) { $EngineView = Join-Path $Bin "engine-view$exe" }
if (-not $DryRun) {
  foreach ($program in @($EngineContent, $EngineView)) {
    if (-not (Test-Path -LiteralPath $program)) { Stop-Usage "$program does not exist; build -Preset $Preset first" }
  }
}

# ---- what runs ----------------------------------------------------------------------------------
$manifest = Join-Path $Out 'manifest.json'
$kitArguments = @('town-kit', $Out, '--meshes', "$Meshes", '--seed', "$Seed", '--setting', $Setting,
  '--picture-side', "$PictureSide")
$buildArguments = @('build-all', $manifest, '--cache', '--ddc', $Ddc)
if ($Jobs -gt 0) { $buildArguments += @('--jobs', "$Jobs") }

$streamed = if ($PageBudgetPct -gt 0) { @('--page-budget-pct', "$PageBudgetPct") } else { @() }
function Get-ViewArguments([string]$name, [string[]]$extra) {
  return @('--scene', (Join-Path $Out 'scene.json'), '--camera-path', (Join-Path $Out 'camera-path.json'),
    '--offscreen', '--benchmark', (Join-Path $Results "$name.jsonl"), '--frames', "$Frames", '--repeat', '1',
    '--width', "$Width", '--height', "$Height", '--raster', $Raster, '--shadows', $Shadows, '--audio', 'off',
    '--ddc', $Ddc, '--materials', $Materials, '--wait-quiet', "$WaitQuiet") + $streamed + $extra
}
$views = @([pscustomobject]@{ name = 'memory'; args = (Get-ViewArguments 'memory' @('--memory-report')) })
for ($i = 1; $i -le $Loads; $i++) {
  $views += [pscustomobject]@{
    name = "load-$i"
    args = (Get-ViewArguments "load-$i" @('--startup-trace', (Join-Path $Results "load-$i.trace.json")))
  }
}

New-Item -ItemType Directory -Force -Path $Results | Out-Null
if ($DryRun) {
  [ordered]@{ dry_run = $true; kit = $kitArguments; build = $buildArguments; views = $views } |
    ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $Results 'plan.json') -Encoding utf8
  Write-Output "planned: $(Join-Path $Results 'plan.json')"
  exit 0
}

# Runs a program with its stdout and stderr in `<name>.out` and `<name>.err` of the results folder;
# its exit code is the answer.
function Invoke-Program([string]$program, [string[]]$arguments, [string]$name) {
  & $program @arguments > (Join-Path $Results "$name.out") 2> (Join-Path $Results "$name.err")
  return $LASTEXITCODE
}

# The last line of a file, which is where both programs say what they did.
function Read-LastJson([string]$path) {
  $last = @(Get-Content -LiteralPath $path | Where-Object { $_.Trim() })[-1]
  if (-not $last) { Stop-Failed "$path is empty" }
  return $last | ConvertFrom-Json
}

# ---- 1 and 2: the kit and the build -------------------------------------------------------------
$buildFile = Join-Path $Out 'build.json'
if ($Stage -eq 'all') {
  $code = Invoke-Program $EngineContent $kitArguments 'kit'
  if ($code -ne 0) { Stop-Failed "town-kit exited $code; $(Join-Path $Results 'kit.err') says why" }
  $code = Invoke-Program $EngineContent $buildArguments 'build'
  if ($code -ne 0) { Stop-Failed "build-all exited $code; $(Join-Path $Results 'build.err') says why" }
  Read-LastJson (Join-Path $Results 'build.out') | ConvertTo-Json -Depth 8 |
    Set-Content -LiteralPath $buildFile -Encoding utf8
}
$kitFile = Join-Path $Out 'kit.json'
foreach ($file in @($kitFile, $buildFile)) {
  if (-not (Test-Path -LiteralPath $file)) { Stop-Failed "$file is missing; run without -Stage loads" }
}
$kit = Get-Content -LiteralPath $kitFile -Raw | ConvertFrom-Json
if (-not $kit.complete -or $kit.setting -ne $Setting -or $kit.meshes -ne $Meshes -or $kit.seed -ne $Seed -or
    $kit.picture_side -ne $PictureSide) {
  Stop-Failed "$kitFile is not a whole $Setting kit of $Meshes meshes at seed $Seed with pictures of $PictureSide"
}

# ---- 3: the loads -------------------------------------------------------------------------------
# One lock for every load, so nothing else's work lands between two that are compared. The child is
# told that the lock is seen to: `gpu-lock.ps1 run` runs its command without a lock, and says so,
# where the lock's folder is missing, and a child that looked for the holder alone would start
# itself again without end.
if (-not $NoLock -and -not $env:ENGINE_GPU_LOCK_HOLDER) {
  $self = @('-NoProfile', '-File', $PSCommandPath, '-NoLock', '-Stage', 'loads', '-Setting', $Setting,
    '-PictureSide', "$PictureSide", '-Meshes', "$Meshes", '-Seed', "$Seed",
    '-Out', $Out, '-Ddc', $Ddc, '-Materials', $Materials, '-Results', $Results, '-Loads', "$Loads",
    '-Frames', "$Frames", '-Width', "$Width", '-Height', "$Height", '-Raster', $Raster, '-Shadows', $Shadows,
    '-PageBudgetPct', "$PageBudgetPct", '-WaitQuiet', "$WaitQuiet", '-EngineContent', $EngineContent, '-EngineView', $EngineView)
  $quoted = ($self | ForEach-Object { "'" + ($_ -replace "'", "''") + "'" }) -join ' '
  & (Join-Path $PSScriptRoot 'gpu-lock.ps1') run -Purpose 'loads of the static town (tools/static-town.ps1)' `
    -Exec "pwsh $quoted"
  exit $LASTEXITCODE
}

# A figure that is not there stops the script: a null in a record reads as a measurement of nothing.
function Get-Figure($object, [string]$path) {
  $at = $object
  foreach ($key in $path -split '\.') {
    if ($null -eq $at -or -not ($at.PSObject.Properties.Name -contains $key)) { $at = $null; break }
    $at = $at.$key
  }
  if ($null -eq $at) { Stop-Failed "the summary has no $path" }
  return $at
}

$summaries = @{}
foreach ($view in $views) {
  Write-Output "static-town: $($view.name)"
  $code = Invoke-Program $EngineView $view.args $view.name
  if ($code -ne 0) { Stop-Failed "engine-view exited $code in $($view.name); $(Join-Path $Results "$($view.name).err") says why" }
  $summaries[$view.name] = Read-LastJson (Join-Path $Results "$($view.name).jsonl")
}

# ---- 4: the record ------------------------------------------------------------------------------
$m = $summaries['memory']
$blocks = @((Get-Figure $m 'memory.exit.owners') | Where-Object { $_.name -eq 'device-local blocks' })[0]
# The process's peak is read on Windows alone (core/platform/address_space.h); elsewhere the summary
# says 0, which here is null and not a peak of nothing.
$peak = Get-Figure $m 'memory.exit.process.peak_commit_mib'
$memory = [ordered]@{
  peak_commit_mib = if ($peak -gt 0) { $peak } else { $null }
  uploaded_commit_mib = Get-Figure $m 'memory.uploaded.process.commit_mib'
  standing_commit_mib = Get-Figure $m 'memory.exit.process.commit_mib'
  scene_device_mib = Get-Figure $m 'memory.exit.place.device_total_mib'
  device_blocks_mib = Get-Figure $blocks 'committed_mib'
  place = Get-Figure $m 'memory.exit.place'
  quiet = $m.quiet
  machine_state = $m.machine_state
}
$timed = @()
$previous = $m
for ($i = 1; $i -le $Loads; $i++) {
  $s = $summaries["load-$i"]
  $at = @{}
  foreach ($milestone in (Get-Figure $s 'startup.milestones')) { $at[$milestone.name] = $milestone.ms }
  foreach ($name in @('main', 'scene_loaded', 'gpu_scene')) {
    if ($null -eq $at[$name]) { Stop-Failed "load-$i has no milestone $name" }
  }
  $timed += [ordered]@{
    load_ms = $at['gpu_scene'] - $at['main']
    scene_loaded_ms = $at['scene_loaded'] - $at['main']
    load = $s.load
    quiet = ($previous.quiet -eq $true -and $s.quiet -eq $true)
    state_before = Get-Figure $previous 'machine_state.end'
    state_after = Get-Figure $s 'machine_state.start'
  }
  $previous = $s
}
# Whether the kit was there already: the town-kit call's own word, which -Stage loads without a call
# of its own does not have.
$kitSaid = Join-Path $Results 'kit.out'
$kept = if (Test-Path -LiteralPath $kitSaid) { (Read-LastJson $kitSaid).kept } else { $true }
$sorted = @($timed | ForEach-Object { [double]$_.load_ms } | Sort-Object)
$middle = [int][Math]::Floor($sorted.Count / 2)
$median = if ($sorted.Count % 2) { $sorted[$middle] } else { ($sorted[$middle - 1] + $sorted[$middle]) / 2 }
$result = [ordered]@{
  format = 'engine.static-town.v1'
  date = (Get-Date).ToString('yyyy-MM-dd')
  device = $m.device
  kit = $kit
  kit_kept = $kept
  # The memory run opened the same files and made the same pipelines just before.
  loads_are = 'second starts'
  build = Get-Content -LiteralPath $buildFile -Raw | ConvertFrom-Json
  settings = [ordered]@{ width = $Width; height = $Height; raster = $Raster; shadows = $Shadows; frames = $Frames
    page_budget_pct = $PageBudgetPct }
  load_ms_median = $median
  memory = $memory
  loads = $timed
}
$resultFile = Join-Path $Results 'result.json'
$result | ConvertTo-Json -Depth 32 | Set-Content -LiteralPath $resultFile -Encoding utf8
$quiet = @($timed | Where-Object { $_.quiet -eq $true }).Count
Write-Output ("static-town: {0}, {1} meshes, load {2:n0} ms (median of {3}, {4} quiet), peak commit {5:n0} MiB, scene on the device {6:n0} MiB" -f
  $Setting, $Meshes, $median, $Loads, $quiet, $memory.peak_commit_mib, $memory.scene_device_mib)
Write-Output "static-town: $resultFile"
exit 0
