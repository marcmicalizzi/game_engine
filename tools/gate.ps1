#!/usr/bin/env pwsh
<#
.SYNOPSIS
  The merge gate over a gate worktree, as one command (roadmap T217; docs/ci/gate.md).

.DESCRIPTION
  A batch's gate:

      pwsh tools/gate.ps1 -Root <gate worktree> -Batch b73 -Logs <dir> [-Server <ssh alias>]

  A follow-up gated by what it changes (AGENTS.md, "What to run, and when"), the same command with
  the tests it can reach, and the checks its change cannot touch left out by name:

      pwsh tools/gate.ps1 -Root <gate worktree> -Batch b73b -Logs <dir> -Reach '<regex>' [-Skip listeners,budgets,weaker-card]

  Either with -Line whole|split: how the suites meet the card (T286; docs/ci/parts-and-the-line.md).

  In order, every step a process of its own with its whole output in -Logs:
    1. the GPU server leg (-Server) started detached: it writes its own verdict file and never holds
       this one;
    2. the documentation check and the lint;
    3. the release build, then the frame budgets alone (T252): carried by their bytes from an
       earlier verdict when the release engine-view and everything they read are the same bytes,
       else flown; then the card's occupancy by pass (T260: the budget file's occupancy flights
       under Nsight, read by starts, a column of the verdict red only for a pass past its limit on a quiet machine (T262), its raw
       capture files deleted; with -BudgetPrevious an over is flown again as a pair against the kept binary, whose
       settled reading decides the column, T327; -Skip occupancy leaves it out); then the Linux leg (the three containers, one after another) started beside
       everything below, and the other three Windows builds (configured if the preset has no build
       tree, three attempts each, each after a short wait for memory to spare);
    4. the suites in two waves through the tree's own `tools/dev.ps1 test`, `-Jobs` each:
       msvc-debug, msvc-minimal and msvc-no-ecs together (the two off-configurations with
       -SkipInvariantGpu), then msvc-release's end-to-end set alone: four suites at once put long
       parts past the GPU lock's 30-minute deadline (b72). With -Line split (T286) the two
       off-configurations' device tests (labelled gpu, less config_invariant) leave wave one and run
       in wave two beside release's, each suite one record over both halves; -Line whole (the
       default) is the line as it was. -Reach anchors wave one's filter, and
       each of its top-level alternatives is first counted with `ctest -N -R` in the three wave-one
       builds: one that selects no test in any of them is red by its name and no suite runs (T271);
    5. each suite's second look, once and alone: a test that gave up waiting for the card (exit 75)
       and engine_editor when it is the suite's only failure;
    6. only when every suite is green: the listener check and the weaker card's leg (the
       renderer's set as a Titan Xp, T162); between them, whatever the suites did, the budgets'
       runs that were over only on a busy machine at the front, flown once more by themselves
       once the Linux leg has ended, so that no container of the gate's runs beside them;
    7. the Linux leg waited for; the integrity read of every kept CTest log; the litter check of the
       gate worktree; the summary and `<Logs>/<Batch>-gate.verdict.json`.

  Verdicts are read from what a leg kept, never from a console line: a suite's from the CTest logs
  `tools/dev.ps1` keeps per pass (copied into -Logs), a container's from its whole transcript. The
  summary fails when any leg that ran left no verdict. Every verdict holds each step's state and its
  source (`states`, `sources`). Exit 0 green, 1 red, 4 nothing red and a step inconclusive (the
  budgets on a busy machine: complete it with -Completes), 2 refused: an unknown
  -Skip name, a -Root that is not a git worktree, a -Logs inside it, or a -Root that is not clean at
  its HEAD (a tracked change, an untracked file git does not ignore, an unfinished merge), since the
  verdict names that commit. A tracked change or a moved HEAD during the run is red. The last
  `<Batch>-gate.verdict.json` in -Logs is set aside first, so no older green outlives a failed run.

  A follow-up that completes an earlier verdict of the same HEAD (T220), when that verdict is green
  in its checks, builds, suites, integrity and tree and holds a step inconclusive, not run or skipped:

      pwsh tools/gate.ps1 -Root <gate worktree> -Batch b73c -Logs <dir> -Completes <dir>/b73b-gate.verdict.json

  It runs no check, build or suite: only the earned steps (listeners, budgets, weaker card, Linux)
  the earlier verdict lacks or holds as inconclusive, less what -Skip names, and writes one folded
  verdict naming each step's source verdict and time. It refuses (exit 2) a verdict of another
  commit, of a tree that changed while it ran, or holding any step red: a red step is a verdict.

  The budgets (-BudgetWaitQuiet, default 120 s, is frame-budget.ps1's -WaitQuiet) keep their own
  states: exit 0 green; 4 (over only on a busy machine) flies the busy runs once more by themselves
  (-Run) at the end, green if they pass then, inconclusive if they come back busy; 6 inconclusive;
  anything else red, and nothing flown again turns a quiet over green. With -BudgetPrevious <dir>
  (the binary tools/after-gate.ps1 -CopyTo kept at the last merge, its kept.json read) the end flight
  is a pair (T253): previous, tip, tip, previous a run, a run over only on a busy machine and within
  the budget file's pair floor is green, one a steady pair finds dearer is red, the rest
  inconclusive; a quiet over is red whatever the pair. A red at the front stops
  nothing, and only a red that is a quiet over is carried by a later gate of the same bytes. Exit 4 of the gate: nothing red, a step inconclusive.

  -EarlySuites (T400), off by default: each of wave one's suites starts when its own build is done,
  beside the builds still to come, and the next build's memory check waits until that suite has run
  -SuiteSettleSeconds. A build that fails after a suite has begun is red as ever: the suites already
  running are waited for and their verdicts kept, no other suite starts, and the builds left are still
  made. An error or Ctrl+C between the first of those builds and the end of wave two waits for what is
  running and writes no verdict. With -Reach or -Completes the switch changes nothing. Without the
  switch the order, the console and the verdict are what they were before it existed.

  -PipelineCache (T292), off by default: every suite the gate starts, its second looks and the weaker
  card's set included, runs with ENGINE_TEST_PIPELINE_CACHE naming one directory,
  <Logs>/<Batch>-pipeline-cache, so a pipeline one suite compiled is the next one's from a file and not
  from the driver's own cache, which drops files between suites (docs/ci/a-runs-pipeline-cache.md). A
  follow-up gate continues in the first gate's directory with -PipelineCacheFrom <dir>, refused when
  there is no such directory. The verdict says what the directory held at the start and holds at the
  end, which turns nothing red. The gate never removes it: that is the coordinator's, after the merge.
  Without the switch no variable is set, and the console and the verdict say nothing of it.

  What it never does: push, merge, install, copy binaries out (tools/after-gate.ps1 does those, after
  the verdict is read), take or wait on the GPU lock itself (every test takes it, ADR-0049), kill a
  process, or write inside -Root other than through the tree's own tools and the one copy of
  -SamplesFrom into the git-ignored content/samples: -Logs must be outside it.
#>
[CmdletBinding(DefaultParameterSetName = 'gate')]
param(
  [Parameter(ParameterSetName = 'gate', Mandatory)][string]$Root,
  [Parameter(ParameterSetName = 'gate', Mandatory)][string]$Batch,
  [Parameter(ParameterSetName = 'gate', Mandatory)][string]$Logs,
  [Parameter(ParameterSetName = 'gate')][string]$Reach = '',
  [Parameter(ParameterSetName = 'gate')][string[]]$Skip = @(),
  [Parameter(ParameterSetName = 'gate')][string]$Server = '',
  [Parameter(ParameterSetName = 'gate')][int]$Jobs = 3,
  [Parameter(ParameterSetName = 'gate')][string]$WeakerCard = 'titanxp',
  [Parameter(ParameterSetName = 'gate')][int]$MemoryWaitMinutes = 15,
  [Parameter(ParameterSetName = 'gate')][string]$SamplesFrom = '',
  [Parameter(ParameterSetName = 'gate')][int]$BudgetWaitQuiet = 120,
  [Parameter(ParameterSetName = 'gate')][string]$BudgetPrevious = '',
  [Parameter(ParameterSetName = 'gate')][string]$Completes = '',
  [Parameter(ParameterSetName = 'gate')][string]$Line = 'whole',
  # Each wave-one suite at its own build's end, not after all three builds (T400). Off by default.
  [Parameter(ParameterSetName = 'gate')][switch]$EarlySuites,
  # Under -EarlySuites, how long the last suite started runs before a build's memory check reads the
  # machine. The one place the figure stands; a parameter only so that the tests need not wait it out.
  [Parameter(ParameterSetName = 'gate')][double]$SuiteSettleSeconds = 120,
  # One pipeline cache for every suite this gate starts (T292). Off by default.
  [Parameter(ParameterSetName = 'gate')][switch]$PipelineCache,
  # Under -PipelineCache, the directory an earlier gate left, to continue in.
  [Parameter(ParameterSetName = 'gate')][string]$PipelineCacheFrom = '',
  [Parameter(ParameterSetName = 'leg', Mandatory)][ValidateSet('linux', 'server')][string]$Leg,
  [Parameter(ParameterSetName = 'leg', Mandatory)][string]$Spec
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/Gate.psm1') -Force

function Write-Json([string]$path, $value) {
  [IO.File]::WriteAllText($path, ($value | ConvertTo-Json -Depth 8), (New-Object System.Text.UTF8Encoding($false)))
}
function Stamp { (Get-Date).ToString('HH:mm:ss') }

# ---- a leg: a process of its own, started by the gate, writing its own verdict file ---------------
if ($PSCmdlet.ParameterSetName -eq 'leg') {
  $s = Get-Content -LiteralPath $Spec -Raw | ConvertFrom-Json
  $verdict = [ordered]@{ leg = $Leg; done = $false; started = (Get-Date).ToString('s'); presets = [ordered]@{} }
  Write-Json $s.Verdict $verdict
  $runs = if ($Leg -eq 'linux') { @($s.Presets | ForEach-Object { @{ Preset = $_; Script = 'tools/linux-build.ps1'; Args = @('-Preset', $_, '-Test') } }) }
          else { , @{ Preset = 'linux-server'; Script = 'tools/remote-build.ps1'; Args = @('-Host', $s.Host, '-Preset', 'linux-server', '-Test', '-Fetch', $s.Fetch) } }
  foreach ($r in $runs) {
    $log = Join-Path $s.Logs "$($s.Batch)-$Leg-$($r.Preset).log"
    Write-Host "$Leg $($r.Preset) start $(Stamp)"
    $code = Start-GateProcess -Script (Join-Path $s.Root $r.Script) -Arguments $r.Args -Log $log -WorkingDirectory $s.Root
    $text = if (Test-Path -LiteralPath $log) { [IO.File]::ReadAllText($log) } else { '' }
    $v = Read-ContainerVerdict -Text $text -Exit $code
    Write-Host "$($Leg.ToUpper()) $($r.Preset) exit $code$(if ($v.Ok) { ' OK' } else { ' NOT GREEN' }): $($v.Line) $(Stamp)"
    $verdict.presets[$r.Preset] = [ordered]@{ ok = $v.Ok; exit = $code; line = $v.Line; log = $log }
    Write-Json $s.Verdict $verdict
  }
  $verdict.done = $true
  $verdict.ended = (Get-Date).ToString('s')
  Write-Json $s.Verdict $verdict
  exit 0
}

# ---- the gate ---------------------------------------------------------------------------------------
# -Skip a,b from `pwsh -File` arrives as one string; either form is split and every name checked.
$Skip = @($Skip | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$unknown = @($Skip | Where-Object { $_ -notin 'linux', 'listeners', 'budgets', 'weaker-card', 'occupancy' })
if ($unknown) { Write-Host "gate: -Skip takes linux, listeners, budgets, weaker-card, occupancy; not $($unknown -join ', ')"; exit 2 }
if ($Completes -and $Reach) { Write-Host 'gate: -Completes runs no suite, so it takes no -Reach'; exit 2 }
# The card's line (T286): `whole`, each suite whole in its wave (the line until batch 84), or `split`,
# the off-configurations' device tests in wave two beside release's.
if ($Line -notin 'whole', 'split') { Write-Host "gate: -Line takes whole or split; not $Line"; exit 2 }
# A reach CTest reads as something else selects nothing and would be green over no test (T270).
$reachFault = Get-ReachFault $Reach
if ($reachFault) { Write-Host $reachFault; exit 2 }
# The directory of an earlier gate to continue in (T292): one that is not there is refused by its name,
# since a new empty one in its place would compile everything again and say nothing.
$cacheDir = ''
if ($PSBoundParameters.ContainsKey('PipelineCacheFrom')) {
  if (-not $PipelineCache) { Write-Host "gate: -PipelineCacheFrom ($PipelineCacheFrom) names the directory -PipelineCache continues in; it needs -PipelineCache beside it"; exit 2 }
  if (-not $PipelineCacheFrom -or -not (Test-Path -LiteralPath $PipelineCacheFrom -PathType Container)) { Write-Host "gate: -PipelineCacheFrom: there is no directory '$PipelineCacheFrom' to continue in; refused"; exit 2 }
  $cacheDir = (Resolve-Path -LiteralPath $PipelineCacheFrom).ProviderPath
}
if (-not (Test-Path -LiteralPath (Join-Path $Root '.git'))) { Write-Host "gate: $Root is not a git worktree"; exit 2 }
$Root = (Resolve-Path -LiteralPath $Root).Path
# -Logs is checked before it is made, so a refused run has made nothing inside the gate worktree (T217-L1).
$Logs = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Logs)
$sep = [IO.Path]::DirectorySeparatorChar
if (($Logs.TrimEnd($sep) + $sep).StartsWith($Root.TrimEnd($sep) + $sep, [StringComparison]::OrdinalIgnoreCase)) {
  Write-Host "gate: -Logs ($Logs) is inside the gate worktree; a gate writes nothing there of its own"; exit 2
}
if ($cacheDir -and ($cacheDir.TrimEnd($sep) + $sep).StartsWith($Root.TrimEnd($sep) + $sep, [StringComparison]::OrdinalIgnoreCase)) {
  Write-Host "gate: -PipelineCacheFrom ($cacheDir) is inside the gate worktree; the suites' cache is kept outside it"; exit 2
}
New-Item -ItemType Directory -Force -Path $Logs | Out-Null
$Logs = (Resolve-Path -LiteralPath $Logs).Path
# The last verdict of this batch name is set aside before anything else can fail, so a run that is
# refused or stops part-way never leaves an older green where after-gate.ps1 would read it (T217-L2).
$verdictPath = Join-Path $Logs "$Batch-gate.verdict.json"
# A -Completes naming the verdict this run would write is refused before that file is set aside, so
# the verdict the caller meant to complete keeps its name (T220-L5).
$completesPath = ''
if ($Completes) {
  $completesPath = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Completes))
  if ([string]::Equals($completesPath, [IO.Path]::GetFullPath($verdictPath), [StringComparison]::OrdinalIgnoreCase)) {
    Write-Host "gate: -Completes names the verdict this run would write ($verdictPath); give the follow-up a -Batch of its own (not $Batch); nothing set aside"; exit 2
  }
}
if (Test-Path -LiteralPath $verdictPath) {
  $aside = Join-Path $Logs ("$Batch-gate.verdict.previous-{0}.json" -f (Get-Date).ToString('yyyyMMdd-HHmmss-fff'))
  Move-Item -LiteralPath $verdictPath -Destination $aside
  Write-Host "gate: the last verdict of $Batch is set aside as $aside"
}
# The verdict names the commit at HEAD, so the tree must be that commit and nothing else: no tracked
# change, no untracked file git does not ignore, no unfinished merge (T217-H1). The primary checkout
# stood in that state on the morning of batch 73 (two unmerged pages and a stray directory).
try { $dirtAtStart = @(Get-WorktreeDirt -Root $Root) } catch { Write-Host "gate: $($_.Exception.Message); refused"; exit 2 }
if ($dirtAtStart) {
  Write-Host "gate: $Root is not clean at its HEAD, so a verdict could not name what it tested; refused:"
  $dirtAtStart | Select-Object -First 20 | ForEach-Object { Write-Host "  $_" }
  exit 2
}
# Git for Windows' Unix tools on PATH for the tests that need them (tools.docs_gate: dirname, mktemp),
# found beside git rather than named (docs/ci/what-to-run.md, "Windows shell-test environment").
$git = Get-Command git -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($IsWindows -and $git) {
  $usr = Join-Path (Split-Path (Split-Path $git.Source)) 'usr/bin'
  if ((Test-Path -LiteralPath $usr) -and ($env:PATH -notlike "*$usr*")) { $env:PATH = "$usr;$env:PATH" }
}

$tip = (& git -C $Root rev-parse HEAD).Trim()
# A follow-up that completes an earlier verdict (T220): read and judged before anything runs.
$fold = $null
if ($Completes) {
  $earlier = $null
  if (Test-Path -LiteralPath $completesPath) { try { $earlier = Get-Content -LiteralPath $completesPath -Raw | ConvertFrom-Json } catch { $earlier = $null } }
  if (-not $earlier) { Write-Host "gate: no readable verdict at $completesPath; refused"; exit 2 }
  $fold = Get-FoldPlan -Earlier $earlier -EarlierPath $completesPath -Tip $tip -Skip $Skip
  if ($fold.Refusal) { Write-Host "gate: $($fold.Refusal); refused"; exit 2 }
}
$entriesBefore = Get-TreeEntries -Root $Root
$dev = Join-Path $Root 'tools/dev.ps1'
$started = Get-Date
$result = [ordered]@{ batch = $Batch; tip = $tip; reach = $Reach; skip = @($Skip); started = $started.ToString('s'); green = $false
                      steps = [ordered]@{}; suites = [ordered]@{}; no_verdict = @(); litter = @(); tree_changed = @()
                      retried_builds = @(); memory_wait_timeouts = @(); states = [ordered]@{}; sources = [ordered]@{}; inconclusive = @() }
if ($fold) {
  # The folded verdict carries the earlier one's record of what this run does not do again.
  foreach ($k in 'steps', 'suites') {
    if ($earlier.PSObject.Properties[$k] -and $earlier.$k) { foreach ($p in $earlier.$k.PSObject.Properties) { $result[$k][$p.Name] = $p.Value } }
  }
  # A step this run flies again overwrites its record below.
  foreach ($k in 'linux', 'weaker_card', 'budgets', 'occupancy', 'reach_counts') { if ($earlier.PSObject.Properties[$k]) { $result[$k] = $earlier.$k } }
  # The suites it keeps ran under the earlier verdict's reach, so the folded verdict says that reach
  # (T220-M1): a fold of a -Reach verdict holds the reach set's suites, never the whole ones.
  $result.reach = if ($earlier.PSObject.Properties['reach']) { "$($earlier.reach)" } else { '' }
  $result.completes = $completesPath
}
$red = New-Object System.Collections.Generic.List[string]
$keptLogs = New-Object System.Collections.Generic.List[object]   # @{ Preset; Path } in the order written
# Whether this run takes the new order (T400): everything the switch changes, below, asks this; only
# the console line that says what the switch does here asks the switch itself. A reach is counted in all three builds before any suite starts (T271), so a follow-up
# keeps the old order; one that completes a verdict runs no suite.
$early = $EarlySuites -and -not $Reach -and -not $fold
if ($early) {
  $result.memory_checks = @()
  $devRuns = New-Object System.Collections.Generic.List[object]   # @{ Name; Process; Clock }: every `dev.ps1 test` started, in order
}
"gate $Batch over $(& git -C $Root log --oneline -1); the tree is clean at its HEAD; $(Stamp)"
if ($Reach) { "follow-up: wave one runs ^($Reach)`$, each alternative counted first (T271), and beside it the checks every change can fail (T235)" }
if ($fold) { "follow-up completing $completesPath ($($earlier.batch), the same tip, its suites $(if ($result.reach) { "under -Reach '$($result.reach)'" } else { 'whole' })): runs $($fold.Run -join ', '), the release build first when one of them flies its binaries, and no check or suite" }
# Whether this run does a step: a batch's gate does every step it does not skip; a follow-up that
# completes a verdict does only the earned steps its plan names.
function Test-Runs([string]$step) { if ($fold) { $step -in $fold.Run } else { $step -notin $Skip } }
if ($Skip) { "skipped by the caller: $($Skip -join ', ')" }
if ($EarlySuites) {
  if ($early) { "early suites (-EarlySuites, T400): each wave-one suite starts when its own build is done, and a build's memory check waits until the last one started has run $SuiteSettleSeconds s" }
  else { "-EarlySuites changes nothing here: $(if ($Reach) { 'under -Reach every build comes before any suite, since the reach is counted in all three' } else { '-Completes runs no suite' })" }
}
if ($PipelineCache) {
  # One directory for every suite this gate starts (T292), handed over in Start-DevTest and nowhere else.
  # What it holds before the first suite is read now: a run of the same batch name finds its last one's.
  if (-not $cacheDir) { $cacheDir = Join-Path $Logs "$Batch-pipeline-cache" }
  New-Item -ItemType Directory -Force -Path $cacheDir | Out-Null
  $cacheBefore = Get-PipelineCacheRecord -Directory $cacheDir
  "pipeline cache (-PipelineCache, T292): every suite keeps its pipelines in $cacheDir, which holds $($cacheBefore.bytes) bytes now"
}

function Get-LastSuiteRunning {
  # Of the suites still running, the one started last, or nothing. Under -EarlySuites only (T400).
  $devRuns | Where-Object { -not $_.Process.HasExited } | Select-Object -Last 1
}

function Wait-SuiteSettle([string]$what) {
  # Under -EarlySuites (T400), a memory check within -SuiteSettleSeconds of a suite's start is taken at
  # the end of that time: a build's check comes right after a suite is started, and would read the
  # machine without the memory its first tests are about to take. It comes before the check's own wait
  # and is no part of it. Read from the run's stopwatch, which no change of the machine's clock moves.
  while (($run = Get-LastSuiteRunning) -and ($left = $SuiteSettleSeconds - $run.Clock.Elapsed.TotalSeconds) -gt 0) {
    Write-Host ("MEMORY-SETTLE {0:N1} s before $what, for $($run.Name) to take its memory $(Stamp)" -f $left)
    Start-Sleep -Milliseconds ([int][math]::Ceiling($left * 1000))
  }
}

function Wait-Memory([double]$commit, [double]$physical, [string]$what) {
  # Commit to spare and physical memory free, in GB, at most -MemoryWaitMinutes; a timeout proceeds,
  # says so and is kept in the verdict (a build that fails for memory is retried anyway). Write-Host,
  # because a string on the pipeline of a function whose result is tested is swallowed by the test
  # (the first gate's lesson).
  if (-not $IsWindows) { return }
  if ($early) { Wait-SuiteSettle $what; $began = Get-Date }
  $deadline = (Get-Date).AddMinutes($MemoryWaitMinutes)
  while ($true) {
    $o = Get-CimInstance Win32_OperatingSystem
    $spare = $o.FreeVirtualMemory / 1MB; $free = $o.FreePhysicalMemory / 1MB
    if ($early -and $spare -ge $commit -and $free -ge $physical) { Add-MemoryCheck $what $began $spare $free $false }
    if ($spare -ge $commit -and $free -ge $physical) { return }
    if ((Get-Date) -ge $deadline) {
      $line = "MEMORY-WAIT TIMED OUT before $what (commit to spare {0:N1} GB, physical free {1:N1} GB); proceeding" -f $spare, $free
      Write-Host $line
      $script:result.memory_wait_timeouts += $line
      if ($early) { Add-MemoryCheck $what $began $spare $free $true }
      return
    }
    Start-Sleep -Seconds 30
  }
}

function Add-MemoryCheck([string]$what, [datetime]$began, [double]$spare, [double]$free, [bool]$timedOut) {
  # Under -EarlySuites (T400), each look before a configure or a build attempt, in the verdict: a suite
  # may be running beside the build, so how long a build waited for memory is part of what the order
  # costs. `at` is when the wait ended, to the millisecond and no date, as text. `suite_running_s` is
  # how long the suite started last had been running as the two figures were read, null with none
  # running. A wait that ended in time says so.
  $beside = Get-LastSuiteRunning
  $besideSeconds = if ($beside) { [math]::Round($beside.Clock.Elapsed.TotalSeconds, 1) } else { $null }
  $now = Get-Date
  $waited = [math]::Round(($now - $began).TotalSeconds, 1)
  $script:result.memory_checks += , ([ordered]@{ before = $what; at = $now.ToString('HH:mm:ss.fff'); waited_s = $waited; timed_out = $timedOut
                                                 commit_spare_gb = [math]::Round($spare, 1); physical_free_gb = [math]::Round($free, 1)
                                                 suite_running_s = $besideSeconds })
  if (-not $timedOut -and $waited -ge 30) { Write-Host "MEMORY-WAIT $waited s before $what, then enough $(Stamp)" }
}

function Get-KeptNames([string]$preset) {
  $dir = Join-Path $Root "build/$preset/Testing/Temporary"
  if (-not (Test-Path -LiteralPath $dir)) { return @() }
  @(Get-ChildItem -LiteralPath $dir -File -Filter 'LastTest-*.log' | ForEach-Object { $_.Name })
}

function Start-DevTest([string]$preset, [string]$filter, [string]$tag, [hashtable]$environment = @{}) {
  # tools/dev.ps1 test as a process of its own; the pass logs it keeps are collected by Complete-DevTest.
  $a = @('test', '-Preset', $preset)
  if ($filter) { $a += @('-Filter', $filter) }
  if ($Jobs -gt 0) { $a += @('-Jobs', "$Jobs") }
  if ($preset -in 'msvc-minimal', 'msvc-no-ecs') { $a += '-SkipInvariantGpu' }
  $saved = @{}
  $console = Join-Path $Logs "$Batch-$preset-$tag.log"
  $holds = Join-Path $Logs "$Batch-$preset-$tag-holds.jsonl"
  $environment['ENGINE_GPU_LOCK_LOG'] = $holds
  if ($PipelineCache) { $environment['ENGINE_TEST_PIPELINE_CACHE'] = $cacheDir }   # read by the test main alone (T292)
  foreach ($k in $environment.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $environment[$k]) }
  try {
    $before = Get-KeptNames $preset
    $p = Start-GateProcess -Script $dev -Arguments $a -Log $console -WorkingDirectory $Root -NoWait
  } finally {
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
    # Where this process had none, the line above leaves the run's cache present and empty for every later
    # step: PowerShell hands a .NET string parameter "" for $null (tools/lib/NoDriver.psm1). So it is removed.
    if ($PipelineCache -and $null -eq $saved['ENGINE_TEST_PIPELINE_CACHE']) { Remove-Item -LiteralPath Env:ENGINE_TEST_PIPELINE_CACHE -ErrorAction SilentlyContinue }
  }
  if ($early) { $devRuns.Add([pscustomobject]@{ Name = "$preset ($tag)"; Process = $p; Clock = [Diagnostics.Stopwatch]::StartNew() }) }
  [pscustomobject]@{ Preset = $preset; Tag = $tag; Process = $p; Before = $before; Console = $console; Holds = $holds; Started = (Get-Date) }
}

function Complete-DevTest($run) {
  $run.Process.WaitForExit()
  $code = $run.Process.ExitCode
  $dir = Join-Path $Root "build/$($run.Preset)/Testing/Temporary"
  $new = @(Get-KeptNames $run.Preset | Where-Object { $_ -notin $run.Before } | Sort-Object)
  $copied = @()
  foreach ($n in $new) {
    $dst = Join-Path $Logs "$Batch-$($run.Preset)-$($run.Tag)-$n"
    Copy-Item -LiteralPath (Join-Path $dir $n) -Destination $dst -Force
    $copied += $dst
    $keptLogs.Add(@{ Preset = $run.Preset; Path = $dst })
  }
  [pscustomobject]@{ Exit = $code; Logs = $copied; Tag = $run.Tag; Console = $run.Console; Holds = $run.Holds }
}

function New-WaveItem([string]$preset, [string]$filter, [string]$tag = 'suite', [switch]$Merge) {
  # One suite's run in a wave: its preset, its filter, the tag its console, holds and kept logs are
  # named by, and whether it completes a record an earlier wave began (the split line's device half).
  [pscustomobject]@{ Preset = $preset; Filter = $filter; Tag = $tag; Merge = [bool]$Merge }
}

function Add-WaveOne([string]$preset) {
  # Under -EarlySuites (T400): one preset's item of wave one, from its own build tree alone, and on the
  # split line its device half's item of wave two. Starts nothing. The old order makes the same items
  # and says the same lines for all presets at once, where the waves start (T286, "The split line"
  # below); a change to one of the two is a change to both.
  if ($Line -ne 'split' -or $preset -eq 'msvc-debug') { $script:wave1 += New-WaveItem $preset $filters[$preset]; return }
  if (-not $result.Contains('split')) { $result.split = [ordered]@{} }
  $e = (Get-SplitPlan -Builds ([ordered]@{ $preset = (Join-Path $Root "build/$preset") }) -Filters $filters)[$preset]
  $result.split[$preset] = [ordered]@{ first = @($e.CpuNames).Count; second = @($e.DeviceNames).Count; fallback = $e.Fallback }
  if ($e.Fallback) { "LINE $preset runs whole in wave one: $($e.Fallback)"; $script:wave1 += New-WaveItem $preset $filters[$preset]; return }
  "LINE $preset split: $(@($e.CpuNames).Count) tests in wave one, $(@($e.DeviceNames).Count) device tests in wave two beside release ($(@($e.DeviceNames) -join ', '))"
  if ($e.Cpu) { $script:wave1 += New-WaveItem $preset $e.Cpu }
  if ($e.Device) { $script:wave2 += New-WaveItem $preset $e.Device 'device' -Merge:([bool]$e.Cpu) }
}

function Start-OwnSuite([string]$preset) {
  # Under -EarlySuites (T400): a preset's wave-one suite the moment its own build is done, beside the
  # builds still to come; its item gains a Run, by which Invoke-Wave knows it as started and waits for
  # it with the rest of its wave. The id is dev.ps1's process.
  Add-WaveOne $preset
  foreach ($item in @($wave1 | Where-Object { -not $_.Run })) {
    $item | Add-Member -NotePropertyName Run -NotePropertyValue (Start-DevTest $item.Preset $item.Filter $item.Tag)
    "SUITE $($item.Preset) started ($($item.Run.Process.Id)) $(Stamp): its own build is done"
  }
}

function Invoke-Wave([object[]]$items, [string]$label, [hashtable]$environment = @{}) {
  # Under -EarlySuites (T400) a wave whose suites began beside the builds started when the first did.
  $begun = if ($early) { $items | Where-Object { $_.Run } | ForEach-Object { $_.Run.Started } | Sort-Object | Select-Object -First 1 }
  "$label start $(if ($begun) { $begun.ToString('HH:mm:ss') } else { Stamp }): $(@($items | ForEach-Object { "$($_.Preset)$(if ($_.Tag -ne 'suite') { " ($($_.Tag))" })" }) -join ', ')"
  $runs = @($items | ForEach-Object { if ($early -and $_.Run) { $_.Run } else { Start-DevTest $_.Preset $_.Filter $_.Tag $environment.Clone() } })
  # Every suite of the wave ends before any second look starts, so a rerun is alone on the card's line.
  $dones = @($runs | ForEach-Object { Complete-DevTest $_ })
  for ($i = 0; $i -lt $runs.Count; $i++) {
    $done = $dones[$i]
    $preset = $runs[$i].Preset
    # `tests` beside the filter: how many tests the suite's kept logs hold, its reruns' included (T271).
    $suite = [ordered]@{ ok = $false; filter = $items[$i].Filter; tests = 0; exits = @($done.Exit); logs = @($done.Logs); reruns = @(); rerun_logs = @(); failed = @(); gave_up = @(); incomplete = @() }
    if ($early) { $suite.started = $runs[$i].Started.ToString('s') }   # beside its build's `ended` (T400)
    # The split line's device half completes the record wave one began for the same suite (T286): one
    # suite, one verdict, its state read over both halves' logs and their second looks.
    $earlier = if ($items[$i].Merge -and $script:result.suites.Contains($preset)) { $script:result.suites[$preset] } else { $null }
    $unexplained = @(if (-not (Test-RunExplained -Exit $done.Exit -Logs $done.Logs)) { $done.Exit })
    $state = Get-SuiteState -Logs $suite.logs
    # This run's own records, before a second look or a merge: a device half that kept none is no
    # verdict on its tests, even beside its first half's records (as a whole suite that kept none is).
    $ownRecords = $state.Records
    foreach ($name in (Get-RerunPlan -State $state)) {
      # A second look carries its run's tag (T291): wave one's are `rerun-<name>`, the weaker card's
      # `weaker-card-rerun-<name>` and the device half's `device-rerun-<name>`, so a part that gives
      # up in wave one and again as the weaker card keeps two consoles, two holds logs and two kept
      # logs, and the second never overwrites the first's console or appends to its holds.
      $rerunTag = if ($items[$i].Tag -eq 'suite') { "rerun-$name" } else { "$($items[$i].Tag)-rerun-$name" }
      "RERUN $preset $name alone $(Stamp)"
      $again = Complete-DevTest (Start-DevTest $preset "^$([regex]::Escape($name))$" $rerunTag $environment.Clone())
      $suite.exits += $again.Exit
      $suite.logs += $again.Logs
      if (-not (Test-RunExplained -Exit $again.Exit -Logs $again.Logs)) { $unexplained += $again.Exit }
      $after = Get-SuiteState -Logs $again.Logs
      $now = if ($after.Tests.Contains($name)) { $after.Tests[$name].Status } else { 'no record' }
      "RERUN $preset ${name}: $now (exit $($again.Exit); tagged $rerunTag)"
      $suite.reruns += "$name`: $now"
      # The verdict names each second look by its own logs (T291).
      $suite.rerun_logs += , ([ordered]@{ test = $name; status = $now; exit = $again.Exit; tag = $rerunTag
                                          console = $again.Console; holds = $again.Holds; logs = @($again.Logs) })
    }
    if ($earlier) {
      $suite.filter = "$($earlier.filter) ; $($suite.filter)"
      $suite.exits = @($earlier.exits) + @($suite.exits); $suite.logs = @($earlier.logs) + @($suite.logs); $suite.reruns = @($earlier.reruns) + @($suite.reruns)
      $suite.rerun_logs = @($earlier.rerun_logs) + @($suite.rerun_logs)
      if ($early) { $suite.started = $earlier.started }
    }
    $state = Get-SuiteState -Logs $suite.logs
    $suite.tests = $state.Tests.Count
    $suite.failed = @($state.Failed); $suite.gave_up = @($state.GaveUp); $suite.incomplete = @($state.Incomplete)
    $why = @()
    if ($earlier -and -not $earlier.ok) { $why += 'its first half was red' }
    if ($earlier -and $ownRecords -eq 0) { $why += 'its device half kept no CTest log: no verdict'; $script:result.no_verdict += "suite $preset ($($items[$i].Tag))" }
    if ($state.Records -eq 0) { $why += 'no CTest log: no verdict'; $script:result.no_verdict += "suite $preset" }
    if ($state.Failed) { $why += "failed: $($state.Failed -join ', ')" }
    if ($state.GaveUp) { $why += "gave up on the card twice: $($state.GaveUp -join ', ')" }
    if ($state.Incomplete) { $why += "cut off: $($state.Incomplete -join ', ')" }
    if ($unexplained) { $why += "dev.ps1 exited $($unexplained -join ',') where its own logs hold no record that explains it" }
    $suite.ok = ($why.Count -eq 0)
    $script:result.suites[$preset] = $suite
    if ($suite.ok) { "SUITE $preset OK ($($state.Tests.Count) tests$(if ($suite.reruns) { '; ' + ($suite.reruns -join '; ') }))" }
    else { "SUITE $preset FAILED ($($why -join '; '))"; $red.Add("$($label.ToLower()) $preset") }
  }
  "$label end $(Stamp)"
}

function Invoke-Step([string]$name, [string]$script, [string[]]$arguments) {
  # Writes its marker and nothing else: the caller reads the code from $result.steps, since a string
  # and a value on one function's pipeline reach the caller's `if` together.
  $code = Start-GateProcess -Script $script -Arguments $arguments -Log (Join-Path $Logs "$Batch-$name.log") -WorkingDirectory $Root
  $script:result.steps[$name] = $code
  "$($name.ToUpper()) exit $code $(Stamp)"
  if ($code -ne 0) { $red.Add($name) }
}

$budgetOwed = $null   # the front flight's busy runs, flown once more at the end (T252)
$budgetCarry = $null  # the earlier verdict the step was carried from (T252)
function Invoke-BudgetsFront {
  # The frame budgets as a step with three states (T220), flown first (T252): right after the
  # release build, before wave one, the other builds and the Linux leg, which is the quietest ten
  # minutes a gate has. When the release engine-view and everything the budgets read are the bytes
  # an earlier verdict in -Logs (or the one -Completes names) decided green or red, the step is
  # carried from it and nothing flies. A flight over only on a busy machine (4, or 6 with busy runs)
  # leaves those runs owed: they fly once more by themselves at the step's old place, after the
  # suites (Complete-Budgets). A quiet over (exit 1) is red, is never flown again, and does not stop
  # the gate: one gate reports everything. Each flight's report.json and per-frame records go in
  # -Logs, never under -Root.
  # The one write the gate itself makes inside -Root: the budgets' sample models into the
  # git-ignored content/samples, the folder's entries copied into it whether or not it exists yet
  # (T217-L3: copying the folder made content/samples/<leaf> when content/samples existed).
  $samplesDir = Join-Path $Root 'content/samples'
  if ($SamplesFrom -and -not (Test-Path -LiteralPath (Join-Path $samplesDir 'Lantern/Lantern.glb'))) {
    New-Item -ItemType Directory -Force -Path $samplesDir | Out-Null
    Get-ChildItem -LiteralPath $SamplesFrom -Force | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $samplesDir -Recurse -Force }
    "copied the entries of $SamplesFrom into content/samples"
  }
  $inputs = Get-BudgetInputs -Root $Root -Preset 'msvc-release'
  $candidates = @(Get-ChildItem -LiteralPath $Logs -File -Filter '*-gate.verdict*.json' | ForEach-Object { $_.FullName })
  if ($completesPath) { $candidates += $completesPath }
  # A pair's red is keyed also by the binary it was flown against (T253): this gate's, when it pairs.
  $keptSha = ''
  if ($BudgetPrevious) {
    Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
    $k0 = Read-KeptBinary -Dir $BudgetPrevious
    if ($k0.Ok) { $keptSha = $k0.Sha256 }
  }
  $carry = if ($inputs.carryable) { Find-BudgetCarry -Digest $inputs.digest -Paths $candidates -KeptSha $keptSha } else { $null }
  if ($carry) {
    $script:budgetCarry = $carry
    $script:result.steps['budgets'] = $carry.Step
    $script:result.budgets = [ordered]@{ state = $carry.State; carried_from = $carry.Path; carried_batch = $carry.Batch; rests_on = @('carried')
                                         wait_quiet_s = $BudgetWaitQuiet; flights = @($carry.Budgets.flights); inputs = $inputs
                                         pair_chains = $(if ($carry.Budgets.PSObject.Properties['pair_chains']) { $carry.Budgets.pair_chains } else { [ordered]@{} }) }
    if ($carry.Budgets.PSObject.Properties['red_by_pair'] -and $carry.Budgets.red_by_pair) { $script:result.budgets.red_by_pair = $carry.Budgets.red_by_pair }
    # Past the build stamp (T258): say which commit's binary flew and which one this tree holds.
    $viewKey = 'build/msvc-release/bin/engine-view' + $(if ($IsWindows) { '.exe' } else { '' })
    $nowStamp = if ($inputs.stamps.Contains($viewKey)) { $inputs.stamps[$viewKey] } else { '' }
    $flownStamp = if ($carry.Budgets.inputs.PSObject.Properties['stamps'] -and $carry.Budgets.inputs.stamps -and $carry.Budgets.inputs.stamps.PSObject.Properties[$viewKey]) { "$($carry.Budgets.inputs.stamps.$viewKey)" } else { '' }
    $built = if ($nowStamp -or $flownStamp) { "; built from $(if ($flownStamp) { $flownStamp } else { 'a commit its verdict does not name' }) then, $(if ($nowStamp) { $nowStamp } else { 'no stamp' }) now" } else { '' }
    "BUDGETS CARRIED from $($carry.Path) ($($carry.Batch)): $($carry.State), the release engine-view and every input the same bytes past the build stamp (digest $($inputs.digest.Substring(0, 16))$built); nothing flown $(Stamp)"
    return
  }
  if (-not $inputs.carryable) { "budgets: nothing to carry by ($($inputs.why -join '; '))" }
  $script_ = Join-Path $Root 'tools/frame-budget.ps1'
  $out1 = Join-Path $Logs "$Batch-budgets-1"
  $t0 = (Get-Date).ToString('s')
  $first = Start-GateProcess -Script $script_ -Arguments @('-Preset', 'msvc-release', '-WaitQuiet', "$BudgetWaitQuiet", '-Out', $out1) -Log (Join-Path $Logs "$Batch-budgets.log") -WorkingDirectory $Root
  $flights = @([ordered]@{ at = 'front'; runs = 'all'; exit = $first; out = $out1; started = $t0; ended = (Get-Date).ToString('s') })
  "BUDGETS exit $first $(Stamp)"
  # Inputs that changed while they flew (a build beside the gate) are no bytes to carry by.
  $afterFlight = Get-BudgetInputs -Root $Root -Preset 'msvc-release'
  if ($afterFlight.digest -ne $inputs.digest) { $inputs.carryable = $false; $inputs.why = @($inputs.why) + 'the inputs changed while they flew' }
  $busy = @()
  if ($first -in 4, 6) {
    $busy = @(Read-BudgetBusyRuns -Path (Join-Path $out1 'report.json'))
    if ($busy) { $script:budgetOwed = [pscustomobject]@{ First = $first; Busy = $busy } }
    elseif ($first -eq 4) { 'BUDGETS exit 4 with no busy run in its report: the code and the report disagree' }
  }
  $state = Get-BudgetStepState -First $first -Busy $busy
  # Only a quiet over is a verdict of these bytes; a red from a run that did not measure flies again (M1).
  if ($state -eq 'red') { $w = Get-BudgetRedWhy -Path (Join-Path $out1 'report.json'); if ($w) { $inputs.carryable = $false; $inputs.why = @($inputs.why) + $w } }
  $script:result.steps['budgets'] = $first
  # Each run's watts from the flight's report, a recorded column held to no limit (T259).
  $script:result.budgets = [ordered]@{ state = $state; rests_on = @('front'); wait_quiet_s = $BudgetWaitQuiet; flights = $flights; inputs = $inputs
                                       board_power = (Read-BudgetBoardPower -Path (Join-Path $out1 'report.json')) }
  if ($script:budgetOwed) { "BUDGETS busy at the front: $($busy -join ', ') fly once more, by themselves, after the suites" }
  elseif ($state -eq 'red') { 'BUDGETS RED at the front: the gate goes on, so that one gate reports everything' }
  else { "BUDGETS $($state.ToUpper())" }
}

function Complete-Budgets {
  # The front flight's busy runs, once more by themselves at the step's old place (T220, T252); the
  # step rests on both flights, and the verdict says so.
  if (-not $script:budgetOwed) { return }
  # Nothing of the gate's own runs beside the end flight: the Linux leg's containers end first (S1).
  Wait-LinuxLeg
  $o = $script:budgetOwed
  $script_ = Join-Path $Root 'tools/frame-budget.ps1'
  $out2 = Join-Path $Logs "$Batch-budgets-2"
  # With -BudgetPrevious, the end flight is a pair (T253): each busy run flown previous, tip, tip,
  # previous beside the binary the last merge kept, and judged side with side against the budget
  # file's floor. A folder that is not a kept binary flies the end flight alone, as before, and says why.
  $endArgs = @('-Preset', 'msvc-release', '-Run', ($o.Busy -join ','), '-WaitQuiet', "$BudgetWaitQuiet", '-Out', $out2)
  $kept = $null
  if ($BudgetPrevious) {
    Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
    $kept = Read-KeptBinary -Dir $BudgetPrevious
    if ($kept.Ok) { $endArgs += @('-Previous', $BudgetPrevious); "BUDGETS paired against $($kept.Said)" }
    else { "BUDGETS not paired: $($kept.Why)"; $kept = $null }
  }
  "BUDGETS again, by themselves: $($o.Busy -join ', ')$(if ($kept) { ', each a pair' }) $(Stamp)"
  $t0 = (Get-Date).ToString('s')
  $again = Start-GateProcess -Script $script_ -Arguments $endArgs -Log (Join-Path $Logs "$Batch-budgets-2.log") -WorkingDirectory $Root
  "BUDGETS again exit $again $(Stamp)"
  $b = $script:result.budgets
  $b.flights = @($b.flights) + [ordered]@{ at = 'end'; runs = ($o.Busy -join ','); exit = $again; out = $out2; started = $t0; ended = (Get-Date).ToString('s'); paired = [bool]$kept }
  $b.state = Get-BudgetStepState -First $o.First -Busy $o.Busy -Again $again
  $b.rests_on = @('front', 'end')
  if ($kept) {
    # The runs a pair completed, and for each how many merges in a row now rest on a pair
    # (tools/after-gate.ps1 records the chains with the binary it keeps; a run at the budget file's
    # tolerance.pair.chain_most is not paired again, and a run that passes by a flight of its own is
    # back at zero, so is not named). Every side-by-side row, a CPU line's and a p99's included, is
    # written as information for whoever decides an inconclusive run.
    $report2 = Join-Path $out2 'report.json'
    $paired = @(Read-BudgetPairedRuns -Path $report2)
    $b.paired_against = [ordered]@{ dir = $BudgetPrevious; commit = $kept.Commit; batch = $kept.Batch; engine_view_sha256 = $kept.Sha256; pair_chains = $kept.PairChains }
    $b.paired_runs = $paired
    $b.pair_lines = @(Read-BudgetPairLines -Path $report2)
    if ($paired.Count -and $b.state -eq 'green') {
      $b.rests_on = @('front', 'end', 'pair')
      $chains = [ordered]@{}
      foreach ($id in @($paired | Sort-Object)) { $chains[$id] = $(if ($kept.PairChains.ContainsKey($id)) { [int]$kept.PairChains[$id] } else { 0 }) + 1 }
      $b.pair_chains = $chains
    }
    # A pair's red is carried as a quiet over is, keyed also by the binary it was flown against
    # (Find-BudgetCarry -KeptSha): recorded when the end flight's red rests on a pair and no quiet over.
    $pairOver = @(Read-BudgetPairedRuns -Path $report2 -Verdict 'pair-over')
    if ($b.state -eq 'red' -and $pairOver.Count -and -not @(Read-BudgetPairedRuns -Path $report2 -Verdict 'over').Count) {
      $b.red_by_pair = [ordered]@{ runs = $pairOver; engine_view_sha256 = $kept.Sha256 }
    }
  }
  # The busy runs' watts are the end flight's (T259).
  $endPower = Read-BudgetBoardPower -Path (Join-Path $out2 'report.json')
  if (-not $b.Contains('board_power') -or $null -eq $b.board_power) { $b.board_power = [ordered]@{} }
  foreach ($k in $endPower.Keys) { $b.board_power[$k] = $endPower[$k] }
  $after = Get-BudgetInputs -Root $Root -Preset 'msvc-release'
  if ($after.digest -ne $b.inputs.digest) { $b.inputs.carryable = $false; $b.inputs.why = @($b.inputs.why) + 'the inputs changed between the two flights' }
  if ($b.state -eq 'red') { $w = Get-BudgetRedWhy -Path (Join-Path $out2 'report.json'); if ($w) { $b.inputs.carryable = $false; $b.inputs.why = @($b.inputs.why) + $w } }
  $script:result.steps['budgets'] = $again
  $script:budgetOwed = $null
  "BUDGETS $($b.state.ToUpper()) (the busy runs on the end flight, the rest on the front one)"
}

function Invoke-Occupancy {
  # The card's occupancy by pass (T260; docs/ci/gate.md, "The card's occupancy by pass"): right after
  # the budgets' front step, flown or carried, and before the Linux leg and the other builds start, so
  # it has the same quiet minutes; the budget file's occupancy flights flown once more under Nsight by
  # `tools/gpu-pass-metrics.ps1 gate`, which takes the GPU lock a flight itself as the budgets do, and
  # read by the zones' starts. **A recorded column that decides only through its limits** (T262): no
  # state among `states`, red (the gate's red) only for a pass past its limit on a quiet machine that a
  # pair against the kept binary did not settle, or for a pair that found the tip dearer (T327), never
  # the gate's inconclusive; a flight that did not record says why in its entry. The gate then sweeps the step's
  # folder for raw capture files the step did not delete and deletes them, naming each.
  # -NotFlown: the budgets were not flown (skipped, or the release build failed), so neither is this
  # step, and the column says so rather than being absent (T266).
  param([string]$NotFlown = '')
  if ('occupancy' -in $Skip) { $script:result.occupancy = [ordered]@{ recorded = 'skipped'; why = 'skipped by the caller' }; return }
  if ($NotFlown) { $script:result.occupancy = [ordered]@{ recorded = 'skipped'; why = $NotFlown }; "OCCUPANCY skipped: $NotFlown"; return }
  $tool = Join-Path $Root 'tools/gpu-pass-metrics.ps1'
  $out = Join-Path $Logs "$Batch-occupancy"
  if (-not (Test-Path -LiteralPath $tool)) {
    $script:result.occupancy = [ordered]@{ recorded = 'not run'; why = 'the tree has no tools/gpu-pass-metrics.ps1' }
    'OCCUPANCY not run: the tree has no tools/gpu-pass-metrics.ps1'; return
  }
  "OCCUPANCY $(Stamp)"
  # A throw anywhere below (the step's table in a shape the lines do not expect, a file the sweep
  # cannot read) is the column's `failed`, never the gate's end: this script stops on any error, and
  # a gate that died here would leave no verdict for a step that decides nothing (T260's read).
  try {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    # With -BudgetPrevious, a flight over its limits is flown again as a pair against the binary the
    # last merge kept (T327; docs/ci/gate-occupancy.md, "An over judged by a pair"), the folder the budgets pair against.
    $stepArgs = @('gate', '-Out', $out, '-Preset', 'msvc-release') + $(if ($BudgetPrevious) { @('-Previous', $BudgetPrevious) } else { @() })
    $code = Start-GateProcess -Script $tool -Arguments $stepArgs -Log (Join-Path $Logs "$Batch-occupancy.log") -WorkingDirectory $Root
    $seconds = [math]::Round($clock.Elapsed.TotalSeconds, 1)
    $file = Join-Path $out 'occupancy.json'
    $occ = $null
    if (Test-Path -LiteralPath $file) { try { $occ = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json } catch { $occ = $null } }
    $left = @(Remove-CaptureRaw -Dir $out)
    # The limit per pass (T262): the step's `state` over its flights' limits. Red, a pass past its limit
    # on a quiet machine, is the gate's red; inconclusive (beside a busy machine), green and none (no
    # limits, nothing judged) hold nothing.
    $state = if ($occ -and $occ.PSObject.Properties['state'] -and $occ.state) { "$($occ.state)" } else { 'none' }
    $record = [ordered]@{ recorded = $(if ($occ) { 'yes' } else { 'not run' }); state = $state; exit = $code; seconds = $seconds; out = $out
                          why = $(if ($occ) { '' } else { "the step exited $code and wrote no occupancy.json (its log: $(Join-Path $Logs "$Batch-occupancy.log"))" })
                          entries = $(if ($occ) { @($occ.entries) } else { @() })
                          pair_chains = $(if ($occ -and $occ.PSObject.Properties['pair_chains'] -and $occ.pair_chains) { $occ.pair_chains } else { [ordered]@{} })
                          raw_left_by_the_step = @($left | ForEach-Object { [ordered]@{ name = $_.Name; bytes = $_.Bytes; deleted = -not $_.Left; error = $_.Left } }) }
    $script:result.occupancy = $record
    if ($occ) { Format-OccupancyLines $occ } else { "OCCUPANCY not run: $($record.why)" }
    foreach ($l in $left) { "OCCUPANCY raw file left by the step: $($l.Name) ($($l.Bytes) bytes), $(if ($l.Left) { "NOT deleted: $($l.Left)" } else { 'deleted by the gate' })" }
    if ($state -eq 'red') {
      $red.Add('occupancy')
      "OCCUPANCY RED: $(Get-OccupancyRedWhy $occ) $(Stamp)"
    }
    "OCCUPANCY done in $seconds s ($(switch ($state) { 'red' { 'red' } 'inconclusive' { 'over beside a busy machine: inconclusive, holds nothing' } 'green' { 'within its limits' } default { 'recorded, no limit judged' } })) $(Stamp)"
  } catch {
    $why = "the step threw: $($_.Exception.Message)"
    if ($script:result.Contains('occupancy') -and $script:result.occupancy -is [Collections.IDictionary]) { $script:result.occupancy.recorded = 'failed'; $script:result.occupancy.why = $why }
    else { $script:result.occupancy = [ordered]@{ recorded = 'failed'; why = $why; out = $out } }
    try { $null = @(Remove-CaptureRaw -Dir $out) } catch { }
    "OCCUPANCY failed (recorded, decides nothing): $why $(Stamp)"
  }
}

function Clear-OccupancyRaw {
  # **Raw capture files a stopped run left** (T260's read): the step's `finally` and the sweep after
  # it cover a step that returns, not a gate stopped or killed while nsys writes its report. So
  # before anything else, every gate sweeps every `*-occupancy` folder of its -Logs (this batch's from
  # an earlier run, an earlier batch's when the coordinator keeps one -Logs), whether or not it flies
  # the step, and names what it deleted in the verdict.
  $found = @()
  try {
    foreach ($d in @(Get-ChildItem -LiteralPath $Logs -Directory -Filter '*-occupancy' -ErrorAction SilentlyContinue)) {
      $found += @(Remove-CaptureRaw -Dir $d.FullName | ForEach-Object { [ordered]@{ name = (Join-Path $d.Name $_.Name); bytes = $_.Bytes; deleted = -not $_.Left; error = $_.Left } })
    }
  } catch { $found += [ordered]@{ name = ''; bytes = 0; deleted = $false; error = "the sweep threw: $($_.Exception.Message)" } }
  if ($found.Count) {
    $script:result.occupancy_raw_swept_at_start = $found
    foreach ($f in $found) { "OCCUPANCY raw file an earlier run left: $($f.name) ($($f.bytes) bytes), $(if ($f.error) { "NOT deleted: $($f.error)" } else { 'deleted' })" }
  }
}

Clear-OccupancyRaw

# 1. The legs beside everything: the server (another machine, started first, never waited for), and
# Linux (waited for at the end), which starts after the budgets' front flight (T252).
$legs = @{}
function Start-LinuxLeg {
  if (-not (Test-Runs 'linux')) { return }
  $legSpec = Join-Path $Logs "$Batch-linux.spec.json"
  Write-Json $legSpec @{ Root = $Root; Logs = $Logs; Batch = $Batch; Verdict = (Join-Path $Logs "$Batch-linux.verdict.json")
                         Presets = @('linux-gcc-release', 'linux-clang-debug', 'linux-clang-minimal') }
  Remove-Item -LiteralPath (Join-Path $Logs "$Batch-linux.verdict.json") -ErrorAction SilentlyContinue
  $legs.linux = Start-GateProcess -Script $PSCommandPath -Arguments @('-Leg', 'linux', '-Spec', $legSpec) -Log (Join-Path $Logs "$Batch-linux.log") -WorkingDirectory $Root -NoWait
  "linux leg started ($($legs.linux.Id)) $(Stamp)"
}
function Wait-LinuxLeg {
  # Once: at the end (step 7), or before the budgets' end flight, whichever comes first (S1).
  if (-not $legs.linux -or $legs.linuxWaited) { return }
  $legs.linuxWaited = $true
  "waiting for the linux leg $(Stamp)"
  $legs.linux.WaitForExit()
  $lr = Read-LegVerdict -Path (Join-Path $Logs "$Batch-linux.verdict.json") -Expected 3
  $script:result.linux = $lr.Verdict
  $lr.Lines
  foreach ($n in $lr.Red) { $red.Add($n) }
  if ($lr.NoVerdict) { "NO VERDICT: $($lr.NoVerdict)"; $script:result.no_verdict += 'linux' }
}
$serverVerdict = Join-Path $Logs "$Batch-server.verdict.json"
if ($Server) {
  $legSpec = Join-Path $Logs "$Batch-server.spec.json"
  Write-Json $legSpec @{ Root = $Root; Logs = $Logs; Batch = $Batch; Verdict = $serverVerdict; Host = $Server; Fetch = (Join-Path $Logs "$Batch-server-fetch") }
  Remove-Item -LiteralPath $serverVerdict -ErrorAction SilentlyContinue
  $sp = Start-GateProcess -Script $PSCommandPath -Arguments @('-Leg', 'server', '-Spec', $legSpec) -Log (Join-Path $Logs "$Batch-server.log") -WorkingDirectory $Root -Detached
  "server leg started detached ($($sp.Id)); its verdict: $serverVerdict"
}

# 2. and 3. The checks and the builds; none of 2. to 5. in a follow-up that completes a verdict,
# whose earlier verdict holds them green at this very commit.
$builds = [ordered]@{}
function Invoke-Build([string]$preset) {
  # Every attempt and its log is kept in the verdict, and a build that passed on a retry is named
  # there: still green, never folded into a plain pass (T217-M2).
  $log = Join-Path $Logs "$Batch-build-$preset.log"
  $record = [ordered]@{ ok = $false; configure = $null; attempts = @(); passed_on_retry = $false }
  $ok = $true
  if (-not (Test-Path -LiteralPath (Join-Path $Root "build/$preset/build.ninja"))) {
    Wait-Memory 10 4 "configure $preset"
    $configureLog = Join-Path $Logs "$Batch-configure-$preset.log"
    $configureExit = Start-GateProcess -Script $dev -Arguments @('configure', '-Preset', $preset) -Log $configureLog -WorkingDirectory $Root
    $record.configure = [ordered]@{ exit = $configureExit; log = $configureLog }
    $ok = $configureExit -eq 0
    if (-not $ok) { "CONFIGURE $preset exit $configureExit ($configureLog)" }
  }
  $attempts = New-Object System.Collections.Generic.List[object]
  if ($ok) {
    foreach ($attempt in 1..3) {
      Wait-Memory 10 4 "build $preset attempt $attempt"
      $attemptLog = "$log.$attempt"
      $buildExit = Start-GateProcess -Script $dev -Arguments @('build', '-Preset', $preset) -Log $attemptLog -WorkingDirectory $Root
      $attempts.Add([ordered]@{ attempt = $attempt; exit = $buildExit; log = $attemptLog })
      if ($buildExit -eq 0) { $record.ok = $true; break }
      "BUILD $preset attempt $attempt failed (exit $buildExit; $attemptLog) $(Stamp)"
    }
  }
  $record.attempts = $attempts.ToArray()
  $record.passed_on_retry = $record.ok -and $attempts.Count -gt 1
  if ($early) { $record.ended = (Get-Date).ToString('s') }   # beside its suite's `started` (T400)
  $script:builds[$preset] = $record
  if ($record.passed_on_retry) {
    "BUILD $preset OK on attempt $($attempts.Count), after $($attempts.Count - 1) failed: a pass on a retry, named in the verdict $(Stamp)"
    $script:result.retried_builds += $preset
  } elseif ($record.ok) { "BUILD $preset OK $(Stamp)" }
  else { "BUILD $preset FAILED after $($attempts.Count) attempt(s)"; $red.Add("build $preset") }
}

function Invoke-EarlyOrder {
  # -EarlySuites (T400): the three builds and both waves, each wave-one suite started when its own
  # build is done: msvc-debug's is the longest thing in a gate and waited 14 to 17 minutes for two
  # builds it does not use. The builds are still one after another, each behind its memory check. A
  # failed build starts no suite from then on; what already runs is waited for, and the builds left are
  # made, so that one gate reports every build.
  # Whatever ends the script in here (an error, Ctrl+C), the `finally` waits for the suites and the
  # Linux leg: none is left behind and none is ended. The `try` stands in this function and not round
  # the gate's body, because a `try`, with a `catch` or without one, makes an error that a module's
  # function would have printed and gone on from (its error preference is the session's, not this
  # script's) end the script: the old order must not gain that.
  $script:wave1 = @(); $script:wave2 = @(); $script:filters = @{}
  (Get-GateFilters).GetEnumerator() | ForEach-Object { $script:filters[$_.Key] = $_.Value }
  $over = $false
  try {
    foreach ($preset in 'msvc-debug', 'msvc-minimal', 'msvc-no-ecs') {
      Invoke-Build $preset
      if (-not @($builds.Values | Where-Object { -not $_.ok })) { Start-OwnSuite $preset }
    }
    if (-not @($builds.Values | Where-Object { -not $_.ok })) {
      Invoke-Wave $wave1 'WAVE 1'
      Invoke-Wave (@(New-WaveItem 'msvc-release' $filters['msvc-release']) + $wave2) 'WAVE 2'
    } elseif ($wave1.Count) {
      # The gate ends no process, so a suite begun before the build failed runs out; its verdict, its
      # second looks included, is kept.
      "SUITES not run but $(@($wave1 | ForEach-Object { $_.Preset }) -join ', '), begun before a build failed: waited for, and nothing more is started"
      Invoke-Wave $wave1 'WAVE 1'
      # On the split line a first half may have run whose device half (all $wave2 holds here) now never
      # does: half a suite is no green suite, whatever its half said.
      foreach ($p in @($wave2 | ForEach-Object { $_.Preset } | Where-Object { $result.suites.Contains($_) })) {
        $result.suites[$p].ok = $false
        $result.suites[$p].device_half = 'not run'
        "SUITES $p ran its first half only: its device tests were not started, so its record is not ok"
      }
    } else { 'SUITES not run: a check or a build failed' }
    $over = $true
  } finally {
    # PowerShell prints the error that ended the script only after this block, so its first line says so.
    if (-not $over) {
      Write-Host "the gate stops here, part-way $(Stamp): an error that stopped it is printed last, once what it started has ended"
      Wait-GateLeftovers -Runs @($devRuns.ToArray(); if ($legs.linux) { [pscustomobject]@{ Name = 'the linux leg'; Process = $legs.linux } })
    }
  }
}

if (-not $fold) {
Invoke-Step 'docs' $dev @('docs')
Invoke-Step 'lint' $dev @('lint')
$checksOk = ($result.steps.docs -eq 0) -and ($result.steps.lint -eq 0)
# The release build first, then the budgets alone on a machine nothing of the gate's is loading, then
# the Linux leg and the other three builds (T252). A failed check does not hold the budgets back:
# they need only the release binary, and one gate reports everything.
Invoke-Build 'msvc-release'
if (Test-Runs 'budgets') {
  if ($builds['msvc-release'].ok) { Invoke-BudgetsFront; Invoke-Occupancy } else { 'BUDGETS not flown: the release build failed'; Invoke-Occupancy -NotFlown 'the release build failed, so the budgets were not flown' }
} else { Invoke-Occupancy -NotFlown 'the budgets are skipped (-Skip budgets)' }
Start-LinuxLeg
$besideBuilds = $early -and $checksOk   # the new order (T400), when no check has failed
if ($besideBuilds) { Invoke-EarlyOrder }
else { foreach ($preset in 'msvc-debug', 'msvc-minimal', 'msvc-no-ecs') { Invoke-Build $preset } }
$result.steps.builds = $builds

# 4. and 5. The suites in two waves, each with its second looks.
$buildsOk = -not @($builds.Values | Where-Object { -not $_.ok })
$reachAdded = @{}
# A follow-up's reach, counted before a suite runs (T271): each top-level alternative listed by
# `ctest -N -R` in the three wave-one builds; one that lists no test in any of them is red by its
# name, and one that could not be counted is red too, so a reach over nothing never reads green.
$reachSelects = $true
if ($Reach -and $checksOk -and $buildsOk) {
  $wave1Builds = [ordered]@{}
  foreach ($p in 'msvc-debug', 'msvc-minimal', 'msvc-no-ecs') { $wave1Builds[$p] = Join-Path $Root "build/$p" }
  $selection = Get-ReachSelection -Reach $Reach -Builds $wave1Builds
  $result.reach_counts = $selection.Record
  $selection.Lines
  foreach ($a in $selection.Empty) { $red.Add("reach selects nothing: '$a'") }
  foreach ($f in $selection.Faults) { $red.Add("reach not counted: $f") }
  # Beside the reach, the checks every change can fail and the tools' tests (T235): a follow-up's
  # Windows half runs what its Linux half's containers run of them, so a page or a script cannot
  # turn the one red and leave the other green.
  $more = Get-ReachAdded -Builds $wave1Builds
  $reachAdded = $more.Added
  $result.reach_added = $more.Names
  foreach ($p in $more.Names.Keys) { "REACH adds in ${p}: $(@($more.Names[$p]).Count) tests that need no driver ($(@($more.Names[$p]) -join ', '))" }
  foreach ($f in $more.Faults) { $red.Add("reach not counted: $f") }
  $reachSelects = -not $selection.Empty -and -not $selection.Faults -and -not $more.Faults
}
$filters = @{}
(Get-GateFilters -Reach $Reach -Added $reachAdded).GetEnumerator() | ForEach-Object { $filters[$_.Key] = $_.Value }
$result.line = $Line
if ($besideBuilds) {
  # Invoke-EarlyOrder has run the waves, or has said why it did not (T400).
} elseif ($checksOk -and $buildsOk -and $reachSelects) {
  $wave1 = @('msvc-debug', 'msvc-minimal', 'msvc-no-ecs' | ForEach-Object { New-WaveItem $_ $filters[$_] })
  $wave2 = @(New-WaveItem 'msvc-release' $filters['msvc-release'])
  if ($Line -eq 'split') {
    # The split line (T286; docs/ci/parts-and-the-line.md, "The line the gate runs"): the two
    # off-configurations' device tests leave wave one, where six chains asked one card for up to
    # six devices and batch 83's gate had nine parts give up, and run in wave two beside release's
    # apps; their other tests stay in wave one beside msvc-debug's whole suite. Each half is a list
    # of names from the build tree's own ctest; a preset whose list cannot be had runs whole.
    $offBuilds = [ordered]@{}
    foreach ($p in 'msvc-minimal', 'msvc-no-ecs') { $offBuilds[$p] = Join-Path $Root "build/$p" }
    $plan = Get-SplitPlan -Builds $offBuilds -Filters $filters
    $result.split = [ordered]@{}
    $wave1 = @(New-WaveItem 'msvc-debug' $filters['msvc-debug'])
    foreach ($p in $plan.Keys) {
      $e = $plan[$p]
      $result.split[$p] = [ordered]@{ first = @($e.CpuNames).Count; second = @($e.DeviceNames).Count; fallback = $e.Fallback }
      if ($e.Fallback) { "LINE $p runs whole in wave one: $($e.Fallback)"; $wave1 += New-WaveItem $p $filters[$p]; continue }
      "LINE $p split: $(@($e.CpuNames).Count) tests in wave one, $(@($e.DeviceNames).Count) device tests in wave two beside release ($(@($e.DeviceNames) -join ', '))"
      if ($e.Cpu) { $wave1 += New-WaveItem $p $e.Cpu }
      # A half with no test is not started; a device half completes the record its first half began.
      if ($e.Device) { $wave2 += New-WaveItem $p $e.Device 'device' -Merge:([bool]$e.Cpu) }
    }
  }
  Invoke-Wave $wave1 'WAVE 1'
  Invoke-Wave $wave2 'WAVE 2'
} elseif (-not $reachSelects) { 'SUITES not run: an alternative of the reach selects no test, or could not be counted' }
else { 'SUITES not run: a check or a build failed' }
$suitesGreen = $checksOk -and $buildsOk -and $reachSelects -and $result.suites.Count -eq 4 -and -not @($result.suites.Values | Where-Object { -not $_.ok })
} else {
  # A follow-up flies the binaries of the tip it names (T220-L4): before a step that runs a release
  # binary (the listener check, the budgets), the release build the plain gate runs, a no-op when
  # build/msvc-release is current and a rebuild of the tip when it is not; a build that fails is red
  # and nothing earned is flown over what it left.
  $checksOk = $true; $buildsOk = $true
  if (@($fold.Run | Where-Object { $_ -in 'listeners', 'budgets' })) {
    Invoke-Build 'msvc-release'
    $result.steps.follow_up_build = $builds['msvc-release']
    $buildsOk = [bool]$builds['msvc-release'].ok
  }
  $suitesGreen = $buildsOk
  if (-not $buildsOk) { 'LISTENERS, BUDGETS, WEAKER CARD not run: the follow-up''s release build failed'; if (Test-Runs 'budgets') { Invoke-Occupancy -NotFlown 'the follow-up''s release build failed, so the budgets were not flown' } }
  # The budgets first here too, before the Linux leg (T252).
  elseif (Test-Runs 'budgets') { Invoke-BudgetsFront; Invoke-Occupancy }
  Start-LinuxLeg
}

# 6. What only a green set of suites earns, and the budgets' busy runs flown again at their old place
# whatever the suites did (they need only the release binary the front flight flew).
if ($suitesGreen -and (Test-Runs 'listeners')) { Invoke-Step 'listeners' (Join-Path $Root 'tools/ci/check-no-listeners.ps1') @('-Preset', 'msvc-release') }
Complete-Budgets
if ($suitesGreen) {
  if (Test-Runs 'weaker-card') {
    $saved = $result.suites['msvc-debug']
    # Its own tag (T286): under 'suite' its console log and its holds were written over wave one's
    # msvc-debug ones (gate b83's suite console is the weaker card's; its holds log holds both). Its
    # second looks carry it too (T291), `weaker-card-rerun-<name>`, beside wave one's `rerun-<name>`.
    Invoke-Wave @(New-WaveItem 'msvc-debug' (Get-WeakerCardFilter) 'weaker-card') 'WEAKER CARD' @{ ENGINE_GFX_TEST_DEVICE = $WeakerCard }
    $result.weaker_card = $result.suites['msvc-debug']; $result.suites['msvc-debug'] = $saved
  }
} else { 'LISTENERS, WEAKER CARD not run: the suites are not all green' }

# 7. The Linux leg, the integrity read, the litter, the summary.
Wait-LinuxLeg
'---- integrity'
$integrity = Get-IntegrityFindings -Logs $keptLogs.ToArray()
$integrity.Lines
"integrity: $($integrity.Records) test records read, $($integrity.Faults) faults"
$result.integrity = @{ records = $integrity.Records; faults = $integrity.Faults; lines = @($integrity.Lines) }
if ($integrity.Faults -gt 0) { $red.Add('integrity') }
if ($PipelineCache) {
  # What the suites left in the run's directory (T292): information, never a red, and nothing is removed.
  $cacheNow = Get-PipelineCacheRecord -Directory $cacheDir
  $result.pipeline_cache = [ordered]@{ directory = $cacheDir; bytes_at_start = $cacheBefore.bytes; bytes = $cacheNow.bytes
                                       files = $cacheNow.files; part_files = $cacheNow.part_files; not_read = $cacheNow.why }
  "PIPELINE CACHE $($cacheNow.bytes) bytes, $($cacheNow.files) cache files, $($cacheNow.part_files) part files left (at the start $($cacheBefore.bytes) bytes) in $cacheDir$(if ($cacheNow.why) { "; not read whole: $($cacheNow.why)" })"
}
try {
  $litter = Get-TreeLitter -Root $Root -Before $entriesBefore   # already one list: @() here would nest it
  # A tracked file changed, a merge begun or HEAD moved while the gate ran: the verdict would name a
  # commit whose tree it did not test (T217-H1; the litter check sees only new untracked entries).
  $changed = @(Get-WorktreeDirt -Root $Root -TrackedOnly)
  $headNow = (& git -C $Root rev-parse HEAD).Trim()
  if ($headNow -ne $tip) { $changed += "HEAD moved from $tip to $headNow" }
} catch {
  $litter = @(); $changed = @("the tree could not be read at the end: $($_.Exception.Message)")
}
$result.litter = @($litter)
if ($litter) { "LITTER in the gate worktree: $($litter -join ', ')"; $red.Add('litter') }
$result.tree_changed = @($changed)
if ($changed) { "TREE CHANGED during the gate: $($changed -join '; ')"; $red.Add('tree changed') }
if ($Server) {
  $sv = if (Test-Path -LiteralPath $serverVerdict) { Get-Content -LiteralPath $serverVerdict -Raw | ConvertFrom-Json } else { $null }
  $result.server = if ($sv -and $sv.done) { $sv } else { "running; its verdict will be $serverVerdict" }
  if ($sv -and $sv.done) { foreach ($p in $sv.presets.PSObject.Properties) { "SERVER $($p.Name) exit $($p.Value.exit): $($p.Value.line) (not part of this verdict)" } }
  else { "SERVER still running; it does not hold this verdict: $serverVerdict" }
}
foreach ($n in $result.no_verdict) { $red.Add("no verdict: $n") }

# Each step's state and the verdict it comes from (T220): what a follow-up reads to know what is left
# to complete, and the folded verdict's record of where every green came from.
# The occupancy's chains of pairs ride in the budgets' map as `occupancy:<id>` (T327;
# Merge-OccupancyPairChains), so the kept binary's kept.json carries them to the next gate's pair.
if ($result.Contains('budgets') -and $result.budgets -is [System.Collections.IDictionary] -and $result.Contains('occupancy')) {
  $merged = Merge-OccupancyPairChains -Chains $(if ($result.budgets.Contains('pair_chains')) { $result.budgets['pair_chains'] } else { $null }) -Occupancy $result['occupancy']
  if ($null -ne $merged) { $result.budgets['pair_chains'] = $merged }
}
$st = $result.states
$own = [ordered]@{ verdict = $verdictPath; batch = $Batch; started = $result.started; ended = '' }
function Set-State([string]$step, [string]$state, [switch]$Kept, [switch]$AndOwn) {
  $st[$step] = $state
  # Always a list, one entry a verdict (assigned whole: an `if` expression would unroll a list of one).
  $list = New-Object System.Collections.Generic.List[object]
  if ($Kept -or $AndOwn -or ($fold -and $step -in 'integrity', 'tree')) { foreach ($e in @($fold.Sources[$step])) { $list.Add($e) } }
  if (-not $Kept) { $list.Add($own) }
  $result.sources[$step] = $list.ToArray()
}
$earned = { param($step, $isRed)
  if ($fold -and $step -notin $fold.Run) {
    # Not run again: green or inconclusive as the earlier verdict holds it, an inconclusive never
    # promoted; any other state is a step this follow-up -Skips, recorded as a plain gate records a
    # skipped step (T220-L1), so no verdict ends holding a state nothing names.
    $was = $fold.States[$step]
    if ($was -in 'green', 'inconclusive') { Set-State $step $was -Kept } else { Set-State $step 'skipped' }
  }
  elseif ($step -in $Skip) { Set-State $step 'skipped' }
  elseif (-not $suitesGreen) { Set-State $step 'not run' }
  else { Set-State $step $(if ($isRed) { 'red' } else { 'green' }) }
}
if ($fold) {
  foreach ($s in 'checks', 'suites') { Set-State $s 'green' -Kept }
  # The follow-up's own release build, when it ran one, is part of the builds' record (T220-L4).
  if (-not $result.steps.Contains('follow_up_build')) { Set-State 'builds' 'green' -Kept }
  elseif ($buildsOk) { Set-State 'builds' 'green' -AndOwn }
  else { Set-State 'builds' 'red' }
} else {
  Set-State 'checks' $(if ($checksOk) { 'green' } else { 'red' })
  Set-State 'builds' $(if ($buildsOk) { 'green' } else { 'red' })
  Set-State 'suites' $(if (-not ($checksOk -and $buildsOk -and $reachSelects)) { 'not run' } elseif ($suitesGreen) { 'green' } else { 'red' })
}
& $earned 'listeners' ($red -contains 'listeners')
& $earned 'weaker-card' ($red -contains 'weaker card msvc-debug')
# The Linux leg runs beside everything, so its state is what it did whether or not the suites were
# green: red or green when it ran, `not run` only when it did not (T220-L3).
$linuxRed = @($red | Where-Object { $_ -like 'linux *' }).Count -or $result.no_verdict -contains 'linux'
if ($legs.linux) { Set-State 'linux' $(if ($linuxRed) { 'red' } else { 'green' }) }
else { & $earned 'linux' $linuxRed }
if ($fold -and 'budgets' -notin $fold.Run) { & $earned 'budgets' $false }
elseif ($result.Contains('budgets') -and $result.budgets -is [System.Collections.IDictionary]) {
  Set-State 'budgets' $result.budgets.state
  # A carried step's source is the flight it rests on, in the verdict it was carried from (T252).
  if ($budgetCarry) { $result.sources['budgets'] = @($budgetCarry.Sources) }
}
else { & $earned 'budgets' $false }
Set-State 'integrity' $(if ($integrity.Faults -gt 0) { 'red' } else { 'green' })
Set-State 'tree' $(if ($litter -or $changed) { 'red' } else { 'green' })
if ($st['budgets'] -eq 'red') { $red.Add('budgets') }
$result.inconclusive = @($st.Keys | Where-Object { $st[$_] -eq 'inconclusive' })
$result.red = @($red | Sort-Object -Unique)
$result.green = ($red.Count -eq 0) -and -not @($st.Values | Where-Object { $_ -notin 'green', 'skipped' })
$result.ended = (Get-Date).ToString('s')
foreach ($s in $result.sources.Values) { foreach ($e in $s) { if ($e.verdict -eq $verdictPath) { $e.ended = $result.ended } } }
if ($fold) { "folded with ${completesPath}: $(@($st.Keys | ForEach-Object { "$_ $($st[$_]) ($(@($result.sources[$_] | ForEach-Object { $_.batch }) -join '+'))" }) -join ', ')" }
Write-Json $verdictPath $result
# The last line says the verdict is written, and whether the server leg trails it (T231): a reader of
# this output knows the gate is done even while the leg runs on, which holds no handle of this one.
$after = " | verdict written: $verdictPath"
if ($Server -and $sp -and -not $sp.HasExited) { $after += " | the server leg trails ($($sp.Id)), its verdict will be $serverVerdict" }
if ($result.green) { "GATE $Batch exit 0 $(Stamp): green at $tip$after"; exit 0 }
if ($result.red.Count) { "GATE $Batch exit 1 $(Stamp): $($result.red -join '; ')$after"; exit 1 }
# Exit 4 is reached only with a state that is neither green nor skipped, so the list is never empty.
"GATE $Batch exit 4 $(Stamp): nothing red, and not green: $(Get-OpenStepsText $st)$after"
exit 4
