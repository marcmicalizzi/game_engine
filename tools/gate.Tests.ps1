#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/gate.ps1, tools/after-gate.ps1 and tools/lib/Gate.psm1. Runs under CTest as two
  tests: `tools.gate` (-Part unit: the module's functions and the refusals that start one process,
  in every configuration) and `tools.gate_scenarios` (-Part scenarios: the real scripts over a
  throwaway repository, registered in msvc-debug only, since the scripts are the same in every
  configuration and the scenarios are most of the time).

.DESCRIPTION
  Nothing here builds, tests, starts a container, opens a device, pushes to a real remote or installs
  anything. A throwaway repository in a fresh directory under the system temp directory stands in for
  the gate worktree, and its `tools/` holds stand-ins for every command the gate runs (`dev.ps1`,
  `linux-build.ps1`, `remote-build.ps1`, `ci/check-no-listeners.ps1`, `frame-budget.ps1`,
  `export-game-sdk.ps1`, `structure-check.ps1`): one small script that does what a scenario file
  says (a test's records in a kept CTest log, an exit code, a build that fails some attempts, a line
  on stdout that may lie, a stray write) and writes every call to a calls log. The real
  tools/gate.ps1 is then run over it with -Root, and its exit code, its markers and its verdict file
  are held to the rules (docs/ci/gate.md):
    - a test that gave up waiting for the card is run once more alone, and the verdict names it;
    - a suite whose only failure is engine_editor gets that test alone once, and no other suite does;
    - the summary fails when a leg left no verdict;
    - a suite's verdict is read from its kept CTest log, not from a console line, and an exit code
      its own logs do not explain (1 over passed records, 75 with no give-up) is red;
    - the integrity read: a record that gave up needs a later one with a verdict, and a record of no
      doctest case is a fault except the three that are so by design;
    - the waves (three suites together, then release), the follow-up's -Reach and -Skip, the
      budgets flown first (after the release build, before the Linux leg, the other builds and the
      suites; carried by their bytes from an earlier verdict, a red only when it is a quiet over;
      their busy runs flown once more at the end, after the Linux leg has ended), the listener check
      only after green suites and red when it fails, the weaker
      card red when it fails, the server leg never holding the verdict, and a file left at the gate
      worktree's root (Sunday's `$null`) or a tracked file changed during the run failing the gate;
    - every build attempt in the verdict, a pass on a retry named, a build failing every attempt red;
    - -EarlySuites (T400): each wave-one suite started when its own build is done and not before, a
      later build's failure red with the suite already begun waited for; and without the switch every
      build before any suite, the console and the verdict with nothing of it;
    - -PipelineCache (T292): one directory named to every suite, second look and the weaker card's set,
      a follow-up continuing in the first gate's, a missing one refused; and without the switch no suite
      given the variable and the verdict with no field of it;
    - a gate worktree that is not clean (a tracked change, an untracked file, an unfinished merge) is
      refused, and the last verdict of the batch is set aside first;
    - after-gate: a fast-forward and never a merge commit, binaries copied (the copy cleared first)
      and installed, a file in use reported and left, the SDK exported outside the gate worktree,
      the fold committed, no push without -Push nor after a failed step (the push case pushes to a
      bare repository in the same scratch directory), and refusals of a red or stale verdict, a dirty
      gate worktree, a main that is not on main and a main the gated tip does not descend from.

      pwsh tools/gate.Tests.ps1 [-Part all|unit|scenarios] [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp, [ValidateSet('all', 'unit', 'scenarios')][string]$Part = 'all')

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/Gate.psm1') -Force
$gateScript = Join-Path $PSScriptRoot 'gate.ps1'
$afterScript = Join-Path $PSScriptRoot 'after-gate.ps1'
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$base = Join-Path ([IO.Path]::GetTempPath()) "engine-gate-$([guid]::NewGuid().ToString('N'))"
$clock = [Diagnostics.Stopwatch]::StartNew()
# A gate under -PipelineCache hands its suites the variable (T292), this file's own test among them; the
# gates run here must not inherit it, or a case that holds it absent would fail in just that gate.
$callersCache = [Environment]::GetEnvironmentVariable('ENGINE_TEST_PIPELINE_CACHE')
Remove-Item Env:ENGINE_TEST_PIPELINE_CACHE -ErrorAction SilentlyContinue

# -Seen: what the check looked at, printed when it fails (docs/ci/tool-output.md).
function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$Seen = $null) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false; Write-Host "       ($($_.Exception.Message))" }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    if ($Seen) { try { @(& $Seen) | ForEach-Object { Write-Host "       saw: $_" } } catch { Write-Host "       (what it saw does not print: $($_.Exception.Message))" } }
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

function Invoke-TGit([string]$dir, [string[]]$gitArgs) {
  $o = & git -C $dir -c user.name=t -c user.email=t@example.com -c commit.gpgsign=false @gitArgs 2>&1
  if ($LASTEXITCODE -ne 0) { throw "git $gitArgs failed: $o" }
  return ($o | Out-String).Trim()
}

function Write-Text([string]$path, [string]$text) {
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
  [IO.File]::WriteAllText($path, $text.Replace("`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))
}

# A kept CTest log in CTest's own layout. A record is "name:status": passed, failed, gaveup (exit 75:
# the footer still says Passed, as CTest writes it), nocase (a doctest summary of zero cases), plain
# (a passing test that prints no doctest summary), incomplete (cut off before its footer).
$recordWriter = @'
function Format-CTestLog([string[]]$records) {
  $out = New-Object System.Text.StringBuilder
  [void]$out.AppendLine('Start testing: Nov 22 14:26 Eastern Standard Time')
  [void]$out.AppendLine('----------------------------------------------------------')
  $i = 0
  foreach ($r in $records) {
    $i++
    $name, $status = $r -split ':', 2
    [void]$out.AppendLine("$i/$($records.Count) Testing: $name")
    [void]$out.AppendLine("$i/$($records.Count) Test: $name")
    [void]$out.AppendLine('Command: "stand-in"')
    [void]$out.AppendLine("`"$name`" start time: Nov 22 14:26 Eastern Standard Time")
    [void]$out.AppendLine('Output:')
    [void]$out.AppendLine('----------------------------------------------------------')
    switch ($status) {
      { $_ -in 'passed', 'regex-passed' } { [void]$out.AppendLine('[doctest] test cases:    2 |    2 passed | 0 failed | 0 skipped') }
      { $_ -in 'failed', 'regex-failed' } { [void]$out.AppendLine('[doctest] test cases:    2 |    1 passed | 1 failed | 0 skipped') }
      'nocase'     { [void]$out.AppendLine('[doctest] test cases:    0 |    0 passed | 0 failed | 4 skipped') }
      'gaveup'     { [void]$out.AppendLine('gpu-lock: gave up waiting for the GPU lock after 1800 s (exit 75)') }
      'plain'      { [void]$out.AppendLine('stand-in: 3 checks passed') }
      'incomplete' { [void]$out.AppendLine('[doctest] running') }
    }
    if ($status -eq 'incomplete') { break }
    [void]$out.AppendLine('<end of output>')
    [void]$out.AppendLine('Test time =   1.00 sec')
    [void]$out.AppendLine('----------------------------------------------------------')
    # A test judged by a regular expression (PASS_REGULAR_EXPRESSION) has a footer of its own: the
    # reason on two lines, and neither "Test Passed." nor "Test Failed.".
    switch ($status) {
      'failed'       { [void]$out.AppendLine('Test Failed.') }
      'regex-passed' { [void]$out.AppendLine('Test Pass Reason:'); [void]$out.AppendLine('Required regular expression found. Regex=[test cases: +[0-9]+ \| +([2-9]|[1-9][0-9]+) passed \| +0 failed]') }
      'regex-failed' { [void]$out.AppendLine('Test Fail Reason:'); [void]$out.AppendLine('Required regular expression not found. Regex=[test cases: +[0-9]+ \| +([2-9]|[1-9][0-9]+) passed \| +0 failed]') }
      default        { [void]$out.AppendLine('Test Passed.') }
    }
    [void]$out.AppendLine("`"$name`" end time: Nov 22 14:27 Eastern Standard Time")
    [void]$out.AppendLine('----------------------------------------------------------')
  }
  $out.ToString()
}
'@
. ([scriptblock]::Create($recordWriter))

# The one stand-in, copied under every command's name; what it does is the scenario's.
$standIn = $recordWriter + @'

$ErrorActionPreference = 'Stop'
$me = [IO.Path]::GetFileNameWithoutExtension($PSCommandPath)
$sc = Get-Content -LiteralPath $env:GATE_STANDIN_SCENARIO -Raw | ConvertFrom-Json -AsHashtable
$state = $env:GATE_STANDIN_STATE
$root = Split-Path -Parent $PSScriptRoot
if ($me -eq 'check-no-listeners') { $root = Split-Path -Parent $root }
# One file a line: the legs run side by side, and two appends to one file at once can lose one.
function Log([string]$what) { Set-Content -LiteralPath (Join-Path $state "call-$([guid]::NewGuid().ToString('N')).log") ("{0} {1}" -f (Get-Date).ToString('HH:mm:ss.fff'), $what) }
function Next([string]$key) {
  $n = Join-Path $state "$key.count"
  $i = if (Test-Path -LiteralPath $n) { [int](Get-Content -LiteralPath $n) } else { 0 }
  Set-Content -LiteralPath $n ($i + 1); $i
}
$preset = ''; $filter = ''
for ($i = 0; $i -lt $args.Count; $i++) {
  if ($args[$i] -eq '-Preset') { $preset = $args[$i + 1] }
  if ($args[$i] -eq '-Filter') { $filter = $args[$i + 1] }
}
Log "$me $($args -join ' ') | device=$env:ENGINE_GFX_TEST_DEVICE"
# A step that is no suite and yet holds the run's pipeline cache, an empty value included, says so (T292).
if (-not ($me -eq 'dev' -and $args[0] -eq 'test') -and $null -ne [Environment]::GetEnvironmentVariable('ENGINE_TEST_PIPELINE_CACHE')) { Log "cache-leaked to=$me" }
switch ($me) {
  'dev' {
    $cmd = $args[0]
    if ($cmd -in 'docs', 'lint') {
      if ($sc.ContainsKey("$cmd-writes")) { foreach ($w in @($sc["$cmd-writes"])) { Set-Content -LiteralPath (Join-Path $root $w) 'stray' } }
      exit $(if ($sc.ContainsKey($cmd)) { $sc[$cmd] } else { 0 })
    }
    if ($cmd -eq 'configure') {
      New-Item -ItemType Directory -Force -Path (Join-Path $root "build/$preset") | Out-Null; Set-Content -LiteralPath (Join-Path $root "build/$preset/build.ninja") ''
      # The ctest the tree was configured with, as a real CMakeCache.txt names it: the stand-in's (T271).
      Set-Content -LiteralPath (Join-Path $root "build/$preset/CMakeCache.txt") "CMAKE_CTEST_COMMAND:INTERNAL=$(Join-Path $root 'tools/ctest.ps1')"
      exit 0
    }
    if ($cmd -eq 'build') {
      # 'build-fails': { preset: n } fails the first n attempts of that preset's build.
      $k = Next "build-$preset"
      $fails = if ($sc.ContainsKey('build-fails') -and $sc['build-fails'].ContainsKey($preset)) { [int]$sc['build-fails'][$preset] } else { 0 }
      # 'build-waits': { preset: [presets] }, named by the scenarios of -EarlySuites alone (T400), holds
      # that preset's build until the suites named have started: a gate that started no suite before its
      # builds were done would hang here, as at the wave's barrier below and with the same one way out.
      # In such a scenario a build also logs its end, and a failed attempt k leaves the mark
      # `build-failed-<preset>@k`, which a suite's barrier can name.
      if ($sc.ContainsKey('build-waits')) {
        $for = if ($sc['build-waits'].ContainsKey($preset)) { @($sc['build-waits'][$preset]) } else { @() }
        $owner = [int]"0$env:GATE_STANDIN_OWNER"
        while (@($for | Where-Object { -not (Test-Path -LiteralPath (Join-Path $state "started-$_")) }).Count) {
          if ($owner -and -not (Get-Process -Id $owner -ErrorAction SilentlyContinue)) { Log "barrier-abandoned build-$preset"; break }
          Start-Sleep -Milliseconds 50
        }
        Log "build-end $preset $k"
        if ($k -lt $fails) { Set-Content -LiteralPath (Join-Path $state "begun-build-failed-$preset@$k") '' }
      }
      if ($k -lt $fails) { Log "build-failed $preset $k"; exit 1 }
      exit 0
    }
    if ($cmd -eq 'test') {
      $k = Next "test-$preset"
      $runs = @($sc.test[$preset])
      $run = if ($k -lt $runs.Count) { $runs[$k] } else { @{ records = @('extra:passed') } }
      Log "test-start $preset $k"
      # The run's pipeline cache as this suite was given it (T292): `in=<dir>`, or `absent`. A run's
      # 'cache', { name: bytes }, is what it leaves in that directory, as a test's devices would.
      $cache = [Environment]::GetEnvironmentVariable('ENGINE_TEST_PIPELINE_CACHE')
      Log "test-cache $preset $k $(if ($null -eq $cache) { 'absent' } else { "in=$cache" })"
      if ($cache -and $run.ContainsKey('cache')) {
        foreach ($name in @($run['cache'].Keys)) {
          $file = Join-Path $cache $name
          New-Item -ItemType Directory -Force -Path (Split-Path -Parent $file) | Out-Null
          [IO.File]::WriteAllBytes($file, [byte[]]::new([int]$run['cache'][$name]))
        }
      }
      if ($run.ContainsKey('barrier')) {
        # The wave's barrier: this run ends only once every suite named has started. It waits on that
        # condition and on no clock (T245): its 60 s deadline was the wave case's one clock, and the
        # case failed once in 55 runs beside a Linux container build and never alone. A gate that ran wave
        # one a suite at a time would leave the first waiting here for good, so that gate hangs the
        # scenarios and CTest's TIMEOUT ends them red: slower, and still never a pass. The one other
        # way out is the test run that owns the barrier being gone (GATE_STANDIN_OWNER, its pid), so a
        # run that is stopped leaves nothing of the stand-in's waiting.
        # A name `preset@k` waits for that preset's k-th run in particular (T286: the split line's device
        # half and release's apps, whose preset's first run began a wave earlier).
        Set-Content -LiteralPath (Join-Path $state "started-$preset") ''
        Set-Content -LiteralPath (Join-Path $state "begun-$preset@$k") ''
        $owner = [int]"0$env:GATE_STANDIN_OWNER"
        $waited = $false
        while (@($run.barrier | Where-Object { -not (Test-Path -LiteralPath (Join-Path $state $(if ($_ -match '@') { "begun-$_" } else { "started-$_" }))) }).Count) {
          if (-not $waited) { Log "barrier-waiting $preset"; $waited = $true }
          if ($owner -and -not (Get-Process -Id $owner -ErrorAction SilentlyContinue)) { Log "barrier-abandoned $preset"; break }
          Start-Sleep -Milliseconds 50
        }
      }
      if (-not $run.ContainsKey('nolog')) {
        $dir = Join-Path $root "build/$preset/Testing/Temporary"
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        $n = Next "log-$preset"
        Set-Content -LiteralPath (Join-Path $dir ('LastTest-20261122-{0:000000}-filter.log' -f $n)) (Format-CTestLog @($run.records)) -NoNewline
      }
      if ($run.ContainsKey('stdout')) { $run.stdout }
      Log "test-end $preset $k"
      $code = if ($run.ContainsKey('exit')) { $run.exit } elseif (@($run.records | Where-Object { $_ -like '*:failed' })) { 8 } elseif (@($run.records | Where-Object { $_ -like '*:gaveup' })) { 75 } else { 0 }
      exit $code
    }
    exit 0
  }
  { $_ -in 'linux-build', 'remote-build' } {
    $code = if ($sc.linux -and $sc.linux.ContainsKey($preset)) { $sc.linux[$preset] } else { 0 }
    # 'linux-hold': { preset: ms } keeps that container running a while and logs its end, so a
    # scenario can see what ran beside it.
    if ($sc.ContainsKey('linux-hold') -and $sc['linux-hold'].ContainsKey($preset)) { Start-Sleep -Milliseconds ([int]$sc['linux-hold'][$preset]); Log "linux-build-end $preset" }
    if ($sc.ContainsKey('linux-silent') -and $sc['linux-silent'] -eq $preset) { exit 0 }
    if ($code -eq 0) { '100% tests passed, 0 tests failed out of 3' } else { '67% tests passed, 1 tests failed out of 3' }
    exit $code
  }
  'ctest' {
    # `ctest --test-dir build/<preset> -N -R <regex> [-LE <label>]` (T271, T235): the tests 'ctest'
    # names for that preset (`name@label` carries a label), else every name the preset's suite runs
    # record; listed as CTest lists them, with its "Total Tests" line.
    # `-L <regex>` keeps the names one of whose labels it matches (`name@a;b` carries two; T286), and
    # 'ctest-fails' names the presets whose ctest exits 1.
    $dir = ''; $re = ''; $le = ''; $l = ''
    for ($i = 0; $i -lt $args.Count; $i++) {
      if ($args[$i] -eq '--test-dir') { $dir = $args[$i + 1] }; if ($args[$i] -eq '-R') { $re = $args[$i + 1] }; if ($args[$i] -eq '-LE') { $le = $args[$i + 1] }
      if ($args[$i] -eq '-L') { $l = $args[$i + 1] }
    }
    $p = Split-Path -Leaf $dir
    if ($sc.ContainsKey('ctest-fails') -and $p -in @($sc['ctest-fails'])) { exit 1 }
    $names = if ($sc.ContainsKey('ctest') -and $sc.ctest.ContainsKey($p)) { @($sc.ctest[$p]) }
             elseif ($sc.ContainsKey('test') -and $sc.test.ContainsKey($p)) { @($sc.test[$p] | ForEach-Object { if ($_.ContainsKey('records')) { @($_.records) } } | ForEach-Object { ($_ -split ':')[0] } | Select-Object -Unique) }
             else { @() }
    "Test project $dir"
    $n = 0
    foreach ($entry in $names) {
      $name, $label = "$entry" -split '@', 2
      if ($re -and $name -cnotmatch $re) { continue }
      if ($le -and @("$label" -split ';' | Where-Object { $_ -match "^($le)$" }).Count) { continue }
      if ($l -and -not @("$label" -split ';' | Where-Object { $_ -match $l }).Count) { continue }
      $n++; "  Test #${n}: $name"
    }
    ''; "Total Tests: $n"; exit 0
  }
  'check-no-listeners' { exit $(if ($sc.ContainsKey('listeners')) { $sc.listeners } else { 0 }) }
  'frame-budget' {
    # 'budgets': an exit code for every flight, or a list of { exit; busy = [run ids] }, one a flight
    # in order. Each flight writes report.json in its -Out as the real one does: two runs, r1 and r2,
    # those named busy over on a busy machine, those named failed as runs that did not measure, and
    # the rest within budget, except that an exit 1 naming no failed run holds r1 over on a quiet
    # machine (the real exit 1 always has a run that is over, failed or malformed).
    $out = ''; for ($i = 0; $i -lt $args.Count; $i++) { if ($args[$i] -eq '-Out') { $out = $args[$i + 1] } }
    $k = Next 'budgets'
    $b = if ($sc.ContainsKey('budgets')) { $sc.budgets } else { 0 }
    # A list of one flight reaches here as that flight (the scenario file's JSON unrolls it).
    $flight = if ($b -is [System.Collections.IList]) { if ($k -lt $b.Count) { $b[$k] } else { @{ exit = 0 } } }
              elseif ($b -is [System.Collections.IDictionary]) { if ($k -eq 0) { $b } else { @{ exit = 0 } } } else { @{ exit = [int]$b } }
    $busy = if ($flight.ContainsKey('busy')) { @($flight.busy) } else { @() }
    $failed = if ($flight.ContainsKey('failed')) { @($flight.failed) } else { @() }
    # 'paired' (T253): runs a pair completed, as the real flight's report holds them with -Previous.
    $paired = if ($flight.ContainsKey('paired')) { @($flight.paired) } else { @() }
    # 'pairover' (T253): runs a steady pair found dearer, the end flight's exit 1 with no quiet over.
    $pairOver = if ($flight.ContainsKey('pairover')) { @($flight.pairover) } else { @() }
    $over = if ([int]$flight.exit -eq 1 -and -not $failed -and -not $pairOver) { @('r1') } else { @() }
    if ($out) {
      New-Item -ItemType Directory -Force -Path $out | Out-Null
      $report = @('r1', 'r2' | ForEach-Object { [ordered]@{ Id = $_; Verdict = $(if ($_ -in $busy) { 'busy' } elseif ($_ -in $failed) { 'failed' } elseif ($_ -in $paired) { 'paired' } elseif ($_ -in $pairOver) { 'pair-over' } elseif ($_ -in $over) { 'over' } else { 'pass' }) } })
      Set-Content -LiteralPath (Join-Path $out 'report.json') (ConvertTo-Json -InputObject $report -Depth 4)
    }
    exit $flight.exit
  }
  'gpu-pass-metrics' {
    # The occupancy step (T260): 'occupancy-raw', files the step "forgot" to delete, left under its
    # -Out for the gate's own sweep; otherwise one flight recorded, its resolve's row.
    $out = ''; for ($i = 0; $i -lt $args.Count; $i++) { if ($args[$i] -eq '-Out') { $out = $args[$i + 1] } }
    New-Item -ItemType Directory -Force -Path (Join-Path $out 'o1') | Out-Null
    if ($sc.ContainsKey('occupancy-raw')) { foreach ($f in @($sc['occupancy-raw'])) { Set-Content -LiteralPath (Join-Path $out $f) 'raw capture bytes' } }
    # 'occupancy-malformed': a table in a shape the console lines do not expect (a recorded entry with
    # no zones), which the gate must record as failed and go on from.
    if ($sc.ContainsKey('occupancy-malformed')) { Set-Content -LiteralPath (Join-Path $out 'occupancy.json') '{"entries":[{"id":"o1","state":"recorded","occupancy":{}}]}'; exit 0 }
    $zone = [ordered]@{ zone = 'resolve'; ms = 5.0; share_pct = 50.0; instants = 30; issue = @{ p50 = 15; p10 = 15; p90 = 15 }; warps = @{ p50 = 20; p10 = 20; p90 = 20 } }
    $entry = [ordered]@{ id = 'o1'; run = 'r1'; state = 'recorded'; why = ''; occupancy = [ordered]@{ state = 'dealt'; tie_checked = $true; frames = 3; frame_ms = 10.0; zones = @($zone) } }
    # 'occupancy-state' (T262): the step judged its flight's limits so (red, inconclusive), the resolve over.
    $top = [ordered]@{ entries = @($entry) }
    if ($sc.ContainsKey('occupancy-state')) {
      $entry.limits = [ordered]@{ state = $sc['occupancy-state']; why = 'stand-in'; over = @('resolve 5.000 ms over its 4.000'); falls = @(); missing = @() }
      $top = [ordered]@{ state = $sc['occupancy-state']; entries = @($entry) }
    }
    Set-Content -LiteralPath (Join-Path $out 'occupancy.json') (ConvertTo-Json -InputObject $top -Depth 8)
    exit 0
  }
  'export-game-sdk' {
    $out = ''; for ($i = 0; $i -lt $args.Count; $i++) { if ($args[$i] -eq '-Out') { $out = $args[$i + 1] } }
    New-Item -ItemType Directory -Force -Path $out | Out-Null; Set-Content -LiteralPath (Join-Path $out 'sdk.json') '{}'
    # 'sdk-writes': a relative write, which lands in whatever directory the export was started in.
    if ($sc.ContainsKey('sdk-writes')) { Set-Content -LiteralPath (Join-Path (Get-Location).Path $sc['sdk-writes']) 'stray' }
    exit $(if ($sc.ContainsKey('sdk')) { $sc.sdk } else { 0 })
  }
  'test-costs' {
    # The cost table's writer and its prediction (T250). Writing: the -Out table with the named
    # tests' rows replaced by one row a test, `<test> stand_in.cpp 1  # <first label>`. -Predict:
    # 'costs-predict' is its exit (3: a part past -Budget, with the OVER line the real one prints).
    $out = ''; $tests = ''; $label = ''; $predict = $false; $budget = ''
    for ($i = 0; $i -lt $args.Count; $i++) {
      switch ($args[$i]) { '-Out' { $out = $args[$i + 1] } '-Tests' { $tests = $args[$i + 1] } '-Label' { $label = $args[$i + 1] } '-Predict' { $predict = $true } '-Budget' { $budget = $args[$i + 1] } }
    }
    if ($predict) {
      $code = if ($sc.ContainsKey('costs-predict')) { [int]$sc['costs-predict'] } else { 0 }
      'x: 1 files, 0 not in the table (0 s); parts'' seconds now: 1 (largest 1); by the table: 1 (largest 1)'
      if ($code -eq 3) { "OVER x.1 is 700 s by the cost table, past the $budget s of work a part has; PARTS 2 fits it (its largest part 350 s)" }
      exit $code
    }
    $names = @($tests -split ',')
    $keep = @(Get-Content -LiteralPath $out | Where-Object { ($_ -split ' ')[0] -notin $names })
    Set-Content -LiteralPath $out (@($keep) + @($names | ForEach-Object { "$_ stand_in.cpp 1  # $(($label -split ',')[0])" }))
    exit 0
  }
  'structure-check' {
    Get-ChildItem -LiteralPath (Join-Path $root 'tools/structure-raises') -File -Filter '*.json' | Remove-Item
    Set-Content -LiteralPath (Join-Path $root 'tools/structure-ceilings.json') '{"folded":true}'; exit 0
  }
}
exit 0
'@

function New-GateRepo([string]$dir) {
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  Invoke-TGit $dir @('init', '-q', '-b', 'main') | Out-Null
  Write-Text (Join-Path $dir '.gitignore') "/build/`n"
  Write-Text (Join-Path $dir 'README.md') 'stand-in tree'
  foreach ($n in 'tools/dev.ps1', 'tools/linux-build.ps1', 'tools/remote-build.ps1', 'tools/ci/check-no-listeners.ps1',
                 'tools/frame-budget.ps1', 'tools/export-game-sdk.ps1', 'tools/structure-check.ps1', 'tools/gpu-pass-metrics.ps1', 'tools/ctest.ps1',
                 'tools/test-costs.ps1') {
    Write-Text (Join-Path $dir $n) $standIn
  }
  Write-Text (Join-Path $dir 'cmake/test-costs.txt') "# the stand-in tree's cost table`nold kept.cpp 5  # earlier`n"
  Write-Text (Join-Path $dir 'tools/structure-ceilings.json') '{}'
  Invoke-TGit $dir @('add', '.') | Out-Null
  Invoke-TGit $dir @('commit', '-q', '-m', 'stand-in tree') | Out-Null
}

function Set-Scenario([string]$name, [hashtable]$scenario) {
  $state = Join-Path $base "state-$name"
  New-Item -ItemType Directory -Force -Path $state | Out-Null
  $scenarioFile = Join-Path $state 'scenario.json'
  Write-Text $scenarioFile ($scenario | ConvertTo-Json -Depth 8)
  $env:GATE_STANDIN_SCENARIO = $scenarioFile
  $env:GATE_STANDIN_STATE = $state
  $env:GATE_STANDIN_OWNER = "$PID"   # the barrier's one way out but its condition (T245)
  $state
}

function Invoke-Gate([string]$name, [hashtable]$scenario, [string[]]$extra = @(), [string]$logsName = '') {
  $state = Set-Scenario $name $scenario
  # Each scenario's suites keep logs of their own: the last scenario's are not this one's.
  foreach ($d in 'msvc-debug', 'msvc-minimal', 'msvc-no-ecs', 'msvc-release') { Remove-Item -LiteralPath (Join-Path $script:repo "build/$d/Testing") -Recurse -Force -ErrorAction SilentlyContinue }
  $logs = Join-Path $base "logs-$(if ($logsName) { $logsName } else { $name })"
  $out = (Invoke-TestScript $gateScript -Root $script:repo -Batch $name -Logs $logs -MemoryWaitMinutes 0 @extra).Out
  $code = $LASTEXITCODE
  $vf = Join-Path $logs "$name-gate.verdict.json"
  [pscustomobject]@{
    Code = $code; Out = $out; Logs = $logs
    Verdict = $(if (Test-Path -LiteralPath $vf) { Get-Content -LiteralPath $vf -Raw | ConvertFrom-Json } else { $null })
    Calls = @(Get-ChildItem -LiteralPath $state -Filter 'call-*.log' | ForEach-Object { (Get-Content -LiteralPath $_.FullName -Raw).Trim() } | Sort-Object)
  }
}

function Invoke-GateRaw([string]$batchName, [string]$logs, [string[]]$extra = @()) {
  # A run whose refusal comes before any step: its code and its words.
  $out = (Invoke-TestScript $gateScript -Root $script:repo -Batch $batchName -Logs $logs -MemoryWaitMinutes 0 @extra).Out
  [pscustomobject]@{ Code = $LASTEXITCODE; Out = $out }
}

function Get-CallTime([object[]]$calls, [string]$pattern, [switch]$Last) {
  $hits = @($calls | Where-Object { $_ -match $pattern } | ForEach-Object { [datetime]::ParseExact(($_ -split ' ')[0], 'HH:mm:ss.fff', $null) })
  if (-not $hits) { return $null }
  if ($Last) { ($hits | Sort-Object)[-1] } else { ($hits | Sort-Object)[0] }
}

$suiteGreen = @{
  'msvc-debug'   = @(@{ records = @('a:passed') })
  'msvc-minimal' = @(@{ records = @('b:passed') })
  'msvc-no-ecs'  = @(@{ records = @('c:passed') })
  'msvc-release' = @(@{ records = @('engine_view.1:passed') })
}

try {
  Write-Host "gate tests ($Part)"
  New-Item -ItemType Directory -Force -Path $base | Out-Null

  if ($Part -in 'all', 'unit') {
  # ---- the module's pure parts ------------------------------------------------------------------
  $fx = Join-Path $base 'fixtures'
  New-Item -ItemType Directory -Force -Path $fx | Out-Null
  $logA = Join-Path $fx 'a.log'
  Write-Text $logA (Format-CTestLog @('t.pass:passed', 't.fail:failed', 't.gave:gaveup', 't.none:nocase', 't.plain:plain', 't.cut:incomplete'))
  $recs = Read-CTestLog -Path $logA
  Test-That 'a kept log reads record by record, and a skipped test''s "Test Passed." footer reads as gave-up' {
    ($recs | ForEach-Object { "$($_.Name)=$($_.Status)" }) -join ',' -eq 't.pass=passed,t.fail=failed,t.gave=gave-up,t.none=passed,t.plain=passed,t.cut=incomplete'
  }
  $logRegex = Join-Path $fx 'regex.log'
  Write-Text $logRegex (Format-CTestLog @('g.pass:regex-passed', 'g.fail:regex-failed', 'g.cut:incomplete'))
  Test-That 'a test judged by a regular expression reads by its reason footer, passed or failed, and is not cut off' {
    $state = Get-SuiteState -Logs @($logRegex)
    $read = Read-CTestLog -Path $logRegex   # the function returns its array whole: name it, then pipe
    (($read | ForEach-Object { "$($_.Name)=$($_.Status)" }) -join ',') -eq 'g.pass=passed,g.fail=failed,g.cut=incomplete' -and
      ($state.Failed -join ',') -eq 'g.fail' -and ($state.Incomplete -join ',') -eq 'g.cut'
  }
  Test-That 'the three records of no case by design, and no others' {
    (Test-NoCaseByDesign 'engine_cli.npc_replay' 'msvc-minimal') -and (Test-NoCaseByDesign 'engine_cli.npc_replay' 'msvc-no-ecs') -and
      (Test-NoCaseByDesign 'engine_view.frame_loop' 'msvc-minimal') -and -not (Test-NoCaseByDesign 'engine_view.frame_loop' 'msvc-no-ecs') -and
      -not (Test-NoCaseByDesign 'engine_cli.npc_replay' 'msvc-debug') -and -not (Test-NoCaseByDesign 'renderer.1' 'msvc-minimal')
  }
  $logB = Join-Path $fx 'b.log'
  Write-Text $logB (Format-CTestLog @('t.gave:passed'))
  Test-That 'integrity: a give-up answered by a later record is not a fault, an unanswered one is, and so is a cut-off record' {
    $one = Get-IntegrityFindings -Logs @(@{ Preset = 'msvc-debug'; Path = $logA }, @{ Preset = 'msvc-debug'; Path = $logB })
    $two = Get-IntegrityFindings -Logs @(@{ Preset = 'msvc-debug'; Path = $logA }, @{ Preset = 'msvc-release'; Path = $logB })
    # one: t.none (no case) and t.cut; two: those and t.gave, whose later record is another preset's.
    $one.Faults -eq 2 -and $two.Faults -eq 3 -and ($one.Lines -match '^GAVE-UP \(answered later\)') -and ($two.Lines -match '^GAVE-UP a\.log t\.gave')
  }
  Test-That 'a suite''s rerun plan: every give-up, and engine_editor only as the only failure' {
    $l1 = Join-Path $fx 'p1.log'; Write-Text $l1 (Format-CTestLog @('x:gaveup', 'engine_editor:failed', 'y:passed'))
    $l2 = Join-Path $fx 'p2.log'; Write-Text $l2 (Format-CTestLog @('engine_editor:failed', 'z:failed'))
    ((Get-RerunPlan -State (Get-SuiteState -Logs @($l1))) -join ',') -eq 'x,engine_editor' -and
      @(Get-RerunPlan -State (Get-SuiteState -Logs @($l2))).Count -eq 0
  }
  $passedLog = Join-Path $fx 'passed.log'; Write-Text $passedLog (Format-CTestLog @('p:passed', 'q:plain'))
  $gaveLog = Join-Path $fx 'gave.log'; Write-Text $gaveLog (Format-CTestLog @('p:passed', 'g:gaveup'))
  $failLog = Join-Path $fx 'fail.log'; Write-Text $failLog (Format-CTestLog @('p:passed', 'f:failed'))
  Test-That 'an exit code is explained only by its own run''s logs: 75 needs a give-up, 1 or 8 a failed or cut-off record' {
    (Test-RunExplained -Exit 0 -Logs @($passedLog)) -and (Test-RunExplained -Exit 75 -Logs @($gaveLog)) -and (Test-RunExplained -Exit 8 -Logs @($failLog)) -and
      -not (Test-RunExplained -Exit 75 -Logs @($passedLog)) -and -not (Test-RunExplained -Exit 75 -Logs @()) -and
      -not (Test-RunExplained -Exit 1 -Logs @($passedLog)) -and -not (Test-RunExplained -Exit 1 -Logs @())
  }
  Test-That 'a container is green only on exit 0 with CTest''s own summary of no failure out of more than none' {
    (Read-ContainerVerdict -Text "x`n100% tests passed, 0 tests failed out of 184`n" -Exit 0).Ok -and
      -not (Read-ContainerVerdict -Text '100% tests passed, 0 tests failed out of 184' -Exit 1).Ok -and
      -not (Read-ContainerVerdict -Text '' -Exit 0).Ok -and
      -not (Read-ContainerVerdict -Text '0% tests passed, 0 tests failed out of 0' -Exit 0).Ok
  }
  $legDir = Join-Path $fx 'legs'
  $leg = { param($name, $text) $p = Join-Path $legDir $name; if ($null -ne $text) { Write-Text $p $text }; Read-LegVerdict -Path $p -Expected 3 }
  $three = '{"leg":"linux","done":true,"presets":{"a":{"ok":true,"exit":0,"line":"x"},"b":{"ok":false,"exit":1,"line":"y"},"c":{"ok":true,"exit":0,"line":"z"}}}'
  Test-That 'the Linux leg: no verdict when it died before finishing its file, wrote half a file, or reported fewer than three containers' {
    $missing = & $leg 'missing.json' $null
    $died = & $leg 'died.json' '{"leg":"linux","done":false,"presets":{"a":{"ok":true,"exit":0,"line":"x"}}}'
    $torn = & $leg 'torn.json' '{"leg":"linux","done":tr'
    $two = & $leg 'two.json' '{"leg":"linux","done":true,"presets":{"a":{"ok":true,"exit":0,"line":"x"},"b":{"ok":true,"exit":0,"line":"y"}}}'
    $whole = & $leg 'three.json' $three
    $missing.NoVerdict -and $died.NoVerdict -match 'did not finish' -and $torn.NoVerdict -and $two.NoVerdict -match 'reported 2 containers' -and
      -not $whole.NoVerdict -and (@($whole.Red) -join ',') -eq 'linux b' -and @($whole.Lines).Count -eq 3
  }
  Test-That 'a git that fails is a fault, never a clean tree or an empty list of untracked files' {
    $broken = Join-Path $fx 'broken'
    Write-Text (Join-Path $broken '.git') "gitdir: $(Join-Path $fx 'no-such-gitdir')"
    $t1 = $false; try { [void](Get-TreeEntries -Root $broken) } catch { $t1 = $_.Exception.Message -match 'git status failed' }
    $t2 = $false; try { [void](Get-WorktreeDirt -Root $broken) } catch { $t2 = $_.Exception.Message -match 'git status failed' }
    $t1 -and $t2
  }
  Test-That 'a follow-up''s reach anchors the three wave-one suites, and release keeps the apps'' set' {
    $f = Get-GateFilters -Reach 'world|docs_check'
    $f['msvc-debug'] -eq '^(world|docs_check)$' -and $f['msvc-no-ecs'] -eq '^(world|docs_check)$' -and
      $f['msvc-release'] -eq '^engine_(view|editor|host|cli|content)(\.([0-9]+|gpu))?$' -and (Get-GateFilters)['msvc-minimal'] -eq ''
  }
  Test-That 'the release suite takes every one of engine_view''s eight parts, and not the frame loop''s own test (T399)' {
    $re = (Get-GateFilters)['msvc-release']
    @(1..8 | Where-Object { "engine_view.$_" -cnotmatch $re }).Count -eq 0 -and 'engine_view.frame_loop' -cnotmatch $re
  }
  $echo = Join-Path $fx 'echo.ps1'
  Write-Text $echo '$args | ConvertTo-Json -Compress'
  Test-That 'arguments reach a leg whole: spaces, quotes, a trailing backslash and an empty one' {
    $want = @('a b', 'say "hi"', 'C:\dir with space\', '', '^(x|y)$')
    $log = Join-Path $fx 'echo out.log'
    $code = Start-GateProcess -Script $echo -Arguments $want -Log $log -WorkingDirectory $fx
    $got = @(Get-Content -LiteralPath $log -Raw | ConvertFrom-Json)
    $code -eq 0 -and $got.Count -eq $want.Count -and -not @(0..($want.Count - 1) | Where-Object { $got[$_] -ne $want[$_] })
  }
  Test-That 'a leg is never started with a relative path' {
    $threw = $false
    try { [void](Start-GateProcess -Script 'echo.ps1' -Log (Join-Path $fx 'x.log') -WorkingDirectory $fx) } catch { $threw = $true }
    $threw
  }
  # T231: a detached leg inherits no handle of the process that starts it. The launching shell's
  # output is a pipe here (what a harness or a `> file` wait reads to its end); the stub leg sleeps
  # past the launch, and the pipe must reach its end when the launcher exits, not when the leg does.
  # The leg runs until the case releases it after reading, an event and not a clock (T245): a leg that
  # held the pipe would keep the read waiting until its own cap, end, and fail the case by the mark;
  # a 15 s bound on the read beside a 20 s sleep could fail on a loaded machine with nothing wrong.
  if ($IsWindows) {
    $stub = Join-Path $fx 'sleeper.ps1'
    $mark = Join-Path $fx 'sleeper.done'
    $release = Join-Path $fx 'sleeper.release'
    Write-Text $stub ("'stub leg started'`n`$cap = (Get-Date).AddSeconds(600)`n" +
      "while (-not (Test-Path -LiteralPath '$release') -and (Get-Date) -lt `$cap) { Start-Sleep -Milliseconds 100 }`n" +
      "Set-Content -LiteralPath '$mark' -Value done`n")
    $launch = Join-Path $fx 'launch.ps1'
    Write-Text $launch ("Import-Module '$(Join-Path $PSScriptRoot 'lib/Gate.psm1')' -Force`n" +
      "`$p = Start-GateProcess -Script '$stub' -Log '$(Join-Path $fx 'sleeper.log')' -WorkingDirectory '$fx' -Detached`n" +
      "`"leg `$(`$p.Id)`"`n")
    # test-child: direct, since when its output ends is what the case is about.
    $psi = [Diagnostics.ProcessStartInfo]::new((Get-Process -Id $PID).Path, "-NoProfile -File `"$launch`"")
    $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true; $psi.UseShellExecute = $false
    $launcher = [Diagnostics.Process]::Start($psi)
    $errTask = $launcher.StandardError.ReadToEndAsync()
    $launchOut = $launcher.StandardOutput.ReadToEnd()   # returns only once no process holds the pipe
    $launcher.WaitForExit(); [void]$errTask.Wait(5000)
    $legPid = if ($launchOut -match 'leg (\d+)') { [int]$Matches[1] } else { 0 }
    $legRunning = $legPid -gt 0 -and $null -ne (Get-Process -Id $legPid -ErrorAction SilentlyContinue) -and -not (Test-Path -LiteralPath $mark)
    Set-Content -LiteralPath $release -Value go
    Test-That 'a detached leg holds no handle of its launcher: the launcher''s redirected output ends while the leg still runs' {
      $legPid -gt 0 -and $legRunning
    }
    if ($legPid) { Wait-Process -Id $legPid -ErrorAction SilentlyContinue }
    Test-That 'and the leg runs to its end, its output in its own log and its id alive as long as it is' {
      (Test-Path -LiteralPath $mark) -and ((Get-Content -LiteralPath (Join-Path $fx 'sleeper.log') -Raw) -match 'stub leg started')
    }
    # A start that fails inside the wrapper (here the log is a directory, so the redirect cannot open
    # it) is written to "<log>.err" and the wrapper exits 1, rather than dying in a hidden console.
    $badLog = Join-Path $fx 'log-is-a-directory'
    New-Item -ItemType Directory -Force -Path $badLog | Out-Null
    $w = Start-GateProcess -Script $stub -Log $badLog -WorkingDirectory $fx -Detached
    $wDone = $w.WaitForExit(60000)
    Test-That 'a leg the wrapper cannot start leaves its error in <log>.err and the wrapper exits 1' {
      $wDone -and $w.ExitCode -eq 1 -and ((Get-Content -LiteralPath "$badLog.err" -Raw) -match 'the leg did not start')
    }
  }
  Test-That 'an unknown -Skip name is refused with exit 2' {
    $o = (Invoke-TestScript $gateScript -Root $fx -Batch x -Logs (Join-Path $base 'skip-logs') -Skip 'linux,budget').Out
    $LASTEXITCODE -eq 2 -and $o -match 'not budget' -and -not (Test-Path -LiteralPath (Join-Path $base 'skip-logs'))
  }
  # ---- T220: the budgets' three states and the follow-up's plan ---------------------------------
  Test-That 'the budgets: 0 green; a quiet over (1) or any other failure red, whatever a second flight says' {
    (Get-BudgetStepState -First 0) -eq 'green' -and (Get-BudgetStepState -First 1) -eq 'red' -and (Get-BudgetStepState -First 3) -eq 'red' -and
      (Get-BudgetStepState -First 5) -eq 'red' -and (Get-BudgetStepState -First 1 -Busy @('r1') -Again 0) -eq 'red'
  }
  Test-That 'the budgets: a busy over flown again alone is green only if it passes then, inconclusive if busy again, red if over quietly' {
    (Get-BudgetStepState -First 4 -Busy @('r1') -Again 0) -eq 'green' -and (Get-BudgetStepState -First 4 -Busy @('r1') -Again 4) -eq 'inconclusive' -and
      (Get-BudgetStepState -First 4 -Busy @('r1') -Again 1) -eq 'red' -and (Get-BudgetStepState -First 4 -Busy @('r1')) -eq 'inconclusive' -and
      (Get-BudgetStepState -First 4) -eq 'red' -and (Get-BudgetStepState -First 6) -eq 'inconclusive' -and
      (Get-BudgetStepState -First 6 -Busy @('r1') -Again 0) -eq 'inconclusive' -and (Get-BudgetStepState -First 6 -Busy @('r1') -Again 1) -eq 'red'
  }
  Test-That 'the busy runs are read from a flight''s report.json, one run or many, and none from a missing or torn file' {
    $one = Join-Path $fx 'report-one.json'; Write-Text $one '{"Id":"r1","Verdict":"busy"}'
    $many = Join-Path $fx 'report-many.json'; Write-Text $many '[{"Id":"r1","Verdict":"pass"},{"Id":"r2","Verdict":"busy"},{"Id":"r3","Verdict":"busy"}]'
    $torn = Join-Path $fx 'report-torn.json'; Write-Text $torn '[{"Id":"r1","Verd'
    ((Read-BudgetBusyRuns -Path $one) -join ',') -eq 'r1' -and ((Read-BudgetBusyRuns -Path $many) -join ',') -eq 'r2,r3' -and
      @(Read-BudgetBusyRuns -Path $torn).Count -eq 0 -and @(Read-BudgetBusyRuns -Path (Join-Path $fx 'no-report.json')).Count -eq 0
  }
  $foldBase = @{ batch = 'b1'; tip = 'abc'; started = 's'; ended = 'e'; tree_changed = @(); litter = @()
                 states = [ordered]@{ checks = 'green'; builds = 'green'; suites = 'green'; integrity = 'green'; tree = 'green'
                                      listeners = 'green'; budgets = 'inconclusive'; 'weaker-card' = 'skipped'; linux = 'green' } }
  $asVerdict = { param($changes) $h = $foldBase.Clone(); $h.states = [ordered]@{}
    foreach ($k in $foldBase.states.Keys) { $h.states[$k] = $foldBase.states[$k] }
    foreach ($k in $changes.Keys) { if ($k -like 'states.*') { $h.states[$k.Substring(7)] = $changes[$k] } else { $h[$k] = $changes[$k] } }
    $h | ConvertTo-Json -Depth 6 | ConvertFrom-Json }
  Test-That 'a follow-up''s plan: the inconclusive and skipped earned steps, less its own -Skip, each kept step named to its verdict' {
    $p = Get-FoldPlan -Earlier (& $asVerdict @{}) -EarlierPath 'v1.json' -Tip 'abc'
    $q = Get-FoldPlan -Earlier (& $asVerdict @{}) -EarlierPath 'v1.json' -Tip 'abc' -Skip @('weaker-card')
    -not $p.Refusal -and ($p.Run -join ',') -eq 'budgets,weaker-card' -and ($q.Run -join ',') -eq 'budgets' -and
      $p.Sources['suites'][0].verdict -eq 'v1.json' -and $p.Sources['suites'][0].batch -eq 'b1'
  }
  Test-That 'a follow-up is refused across two HEADs, over a dirty tree, over any red step, over core steps not green, and with nothing to run' {
    $why = { param($changes, $tip = 'abc') (Get-FoldPlan -Earlier (& $asVerdict $changes) -EarlierPath 'v1.json' -Tip $tip).Refusal }
    (& $why @{} 'def') -match 'two HEADs' -and (& $why @{ tree_changed = @('README.md') }) -match 'dirty tree' -and
      (& $why @{ litter = @('$null') }) -match 'dirty tree' -and (& $why @{ 'states.budgets' = 'red' }) -match 'budgets red.*no follow-up turns it green' -and
      (& $why @{ 'states.suites' = 'not run' }) -match 'suites not run' -and
      (& $why @{ 'states.budgets' = 'green'; 'states.weaker-card' = 'green' }) -match 'nothing this follow-up would run' -and
      (Get-FoldPlan -Earlier ([pscustomobject]@{ tip = 'abc'; green = $false }) -EarlierPath 'old.json' -Tip 'abc').Refusal -match 'records no step states'
  }
  Test-That 'a follow-up is refused over an earlier verdict whose own red or no-verdict list is not empty, whatever its states say (T220-L2)' {
    $why = { param($changes) (Get-FoldPlan -Earlier (& $asVerdict $changes) -EarlierPath 'v1.json' -Tip 'abc').Refusal }
    (& $why @{ red = @('something new') }) -match 'v1\.json is red \(something new\)' -and
      (& $why @{ no_verdict = @('linux') }) -match 'no verdict for linux' -and -not (& $why @{ red = @(); no_verdict = @() })
  }
  Test-That 'the steps an exit 4 or a refusal names: every state but green and skipped, grouped by state, from either form of the states' {
    $d = [ordered]@{ checks = 'green'; budgets = 'inconclusive'; linux = 'skipped'; listeners = 'not run'; 'weaker-card' = 'inconclusive' }
    $o = [pscustomobject]$d
    (Get-OpenStepsText $d) -eq 'inconclusive: budgets, weaker-card; not run: listeners' -and (Get-OpenStepsText $o) -eq (Get-OpenStepsText $d) -and
      (Get-OpenStepsText ([ordered]@{ checks = 'green'; linux = 'skipped' })) -eq ''
  }
  Test-That '-Completes takes no -Reach' {
    $o = (Invoke-TestScript $gateScript -Root $fx -Batch x -Logs (Join-Path $base 'completes-logs') -Completes 'v.json' -Reach 'x').Out
    $LASTEXITCODE -eq 2 -and $o -match 'takes no -Reach' -and -not (Test-Path -LiteralPath (Join-Path $base 'completes-logs'))
  }
  Test-That 'a reach in a regex CTest does not have is refused with exit 2, before anything is made (T270)' {
    $o = (Invoke-TestScript $gateScript -Root $fx -Batch x -Logs (Join-Path $base 'reach-logs') -Reach 'water\.\d|tools\..*').Out
    $LASTEXITCODE -eq 2 -and $o -match 'CTest''s regex does not have' -and -not (Test-Path -LiteralPath (Join-Path $base 'reach-logs')) -and
      (Get-ReachFault 'water\.[0-9]+|tools\..*|docs_check') -eq '' -and (Get-ReachFault '') -eq '' -and (Get-ReachFault 'a\w+') -match 'holds \\w'
  }
  Test-That 'a reach''s top-level alternatives: split at a | outside parentheses and brackets and not escaped, an empty one kept (T271)' {
    ((Split-ReachAlternatives 'water\.[0-9]+|tools\..*|docs_check') -join ' ; ') -eq 'water\.[0-9]+ ; tools\..* ; docs_check' -and
      ((Split-ReachAlternatives '(a|b)|c') -join ' ; ') -eq '(a|b) ; c' -and ((Split-ReachAlternatives '[|]x|y') -join ' ; ') -eq '[|]x ; y' -and
      ((Split-ReachAlternatives 'a\|b|c') -join ' ; ') -eq 'a\|b ; c' -and @(Split-ReachAlternatives 'a||b').Count -eq 3 -and
      @(Split-ReachAlternatives 'one').Count -eq 1
  }
  # A build tree whose CMakeCache.txt names a stand-in ctest that prints what the fixture says.
  $ctb = Join-Path $fx 'ctest-build'
  Write-Text (Join-Path $fx 'ctest-standin.ps1') @'
$re = ''; for ($i = 0; $i -lt $args.Count; $i++) { if ($args[$i] -eq '-R') { $re = $args[$i + 1] } }
'Test project x'
if ($re -match 'broken') { 'RegularExpression::compile(): Unmatched [].'; ''; 'Total Tests: 0'; exit 0 }
if ($re -match 'fails') { exit 1 }
$n = 0; foreach ($t in 'water.1', 'water.2', 'tools.game_sdk', 'tools.game_sdk_refusals', 'tools.gate', 'tools.gate_scenarios') { if ($t -match $re) { $n++; "  Test #${n}: $t" } }
''; "Total Tests: $n"
'@
  Write-Text (Join-Path $ctb 'CMakeCache.txt') "CMAKE_COMMAND:INTERNAL=cmake`nCMAKE_CTEST_COMMAND:INTERNAL=$(Join-Path $fx 'ctest-standin.ps1')`n"
  Test-That 'ctest -N is read for its count and names, and a regex CTest cannot compile, a failed ctest or no ctest is no count (T271)' {
    $two = Get-CTestList -BuildDir $ctb -Regex '^(water\.[0-9]+)$'
    $none = Get-CTestList -BuildDir $ctb -Regex '^(nosuch)$'
    $broken = Get-CTestList -BuildDir $ctb -Regex '^(broken[)$'
    $fails = Get-CTestList -BuildDir $ctb -Regex '^(fails)$'
    $two.Count -eq 2 -and ($two.Names -join ',') -eq 'water.1,water.2' -and $none.Count -eq 0 -and -not $none.Why -and
      $null -eq $broken.Count -and $broken.Why -match 'cannot compile' -and $null -eq $fails.Count -and $fails.Why -match 'exited 1' -and
      (Get-CTestCommand -BuildDir $ctb) -eq (Join-Path $fx 'ctest-standin.ps1')
  }
  Test-That 'a reach''s selection: each alternative counted in every build, one that selects nothing anywhere named, one not counted a fault (T271)' {
    $s = Get-ReachSelection -Reach 'water\.[0-9]+|nosuch|fails' -Builds ([ordered]@{ 'msvc-debug' = $ctb; 'msvc-minimal' = $ctb })
    (@($s.Empty) -join ',') -eq 'nosuch' -and @($s.Faults).Count -eq 2 -and $s.Record['water\.[0-9]+']['msvc-minimal'] -eq 2 -and
      $s.Lines[0] -eq "REACH 'water\.[0-9]+' selects 2 in msvc-debug, 2 in msvc-minimal" -and $s.Lines[2] -match 'NOT COUNTED in msvc-debug'
  }
  Test-That 'a follow-up''s wave one adds, beside its reach, the checks every change can fail, and in msvc-debug the tools'' tests but the scenarios (T235)' {
    $more = Get-ReachAdded -Builds ([ordered]@{ 'msvc-debug' = $ctb; 'msvc-minimal' = $ctb })
    $f = Get-GateFilters -Reach 'world' -Added $more.Added
    $dbg = @($more.Names['msvc-debug']); $min = @($more.Names['msvc-minimal'])
    @($more.Faults).Count -eq 0 -and $dbg -contains 'structure_check' -and $dbg -contains 'docs_check' -and $dbg -contains 'lint.banned_patterns' -and
      $dbg -contains 'tools.gate' -and $dbg -notcontains 'tools.gate_scenarios' -and $min -contains 'structure_check' -and $min -notcontains 'tools.gate' -and
      $f['msvc-debug'] -match '^\^\(world\|.*\|structure_check\|.*\|tools\\\.gate\)\$$' -and $f['msvc-minimal'] -match '^\^\(world\|lint\\\.banned_patterns\|' -and
      $f['msvc-minimal'] -notmatch 'tools' -and (Get-GateFilters -Reach 'world')['msvc-no-ecs'] -eq '^(world)$' -and
      ('tools.gate' -match $f['msvc-debug']) -and ('tools.gate_scenarios' -notmatch $f['msvc-debug']) -and ('structure_check' -match $f['msvc-minimal'])
  }
  # By its whole name: tools.game_sdk, whose name begins the same, stays. The stand-in ctest reads no
  # -LE, so this is the names' rule alone; in a build tree tools.game_sdk is out by its label, gpu.
  Test-That 'the SDK exporter''s refusals are left out of a follow-up''s added tests as the scenarios are, and tools.game_sdk is not left out with them (T489)' {
    $more = Get-ReachAdded -Builds ([ordered]@{ 'msvc-debug' = $ctb })
    $f = Get-GateFilters -Reach 'world' -Added $more.Added
    $dbg = @($more.Names['msvc-debug'])
    $dbg -contains 'tools.game_sdk' -and $dbg -notcontains 'tools.game_sdk_refusals' -and
      'tools.game_sdk' -match $f['msvc-debug'] -and 'tools.game_sdk_refusals' -notmatch $f['msvc-debug']
  }
  Test-That 'the weaker card''s set takes water whole or in its parts, and nothing beside it (T270)' {
    $w = Get-WeakerCardFilter
    'water' -match $w -and 'water.1' -match $w -and 'water.3' -match $w -and 'renderer.4' -match $w -and 'engine_cli.gpu' -match $w -and
      'water_x' -notmatch $w -and 'water.' -notmatch $w -and 'engine_cli' -notmatch $w -and
      # W295's two device parts (batch 87), and not their modules' CPU halves or another part.
      'water_live.gpu' -match $w -and 'scene_collision.gpu' -match $w -and 'water_live' -notmatch $w -and
      'scene_collision' -notmatch $w -and 'water_live.gpux' -notmatch $w -and 'water_liveXgpu' -notmatch $w
  }
  # ---- T400: a gate that stops part-way waits for what it had running, and ends nothing -------------
  # Stand-in processes with the four members the wait reads: no process is started and no clock read.
  $newRun = { param([string]$name, [bool]$over)
    $p = [pscustomobject]@{ Id = 7; HasExited = $over; ExitCode = 3; Waits = 0 }
    $p | Add-Member -MemberType ScriptMethod -Name WaitForExit -Value { $this.Waits++; $this.HasExited = $true }
    [pscustomobject]@{ Name = $name; Process = $p } }
  $left = @((& $newRun 'msvc-debug (suite)' $false), (& $newRun 'msvc-minimal (suite)' $true), (& $newRun 'the linux leg' $false))
  $said = @(Wait-GateLeftovers -Runs $left 6>&1 | ForEach-Object { "$_" })
  Test-That 'a gate that stops part-way waits for each run still going, says so, and passes by one already over (T400)' {
    (@($left | ForEach-Object { $_.Process.Waits }) -join ',') -eq '1,0,1' -and $said.Count -eq 4 -and
      $said[0] -match '^the gate stopped early with msvc-debug \(suite\) running \(7\): waited for, not ended ' -and
      $said[1] -match '^msvc-debug \(suite\) ran out, exit 3 .*; no verdict is written$' -and $said[2] -match 'the linux leg running' -and
      @(Wait-GateLeftovers -Runs @() 6>&1).Count -eq 0
  } { $said }
  # ---- T286: the split line's halves, from a build tree's own lists --------------------------------
  $splb = Join-Path $fx 'split-build'
  Write-Text (Join-Path $fx 'ctest-split.ps1') @'
$re = ''; $l = ''; for ($i = 0; $i -lt $args.Count; $i++) { if ($args[$i] -eq '-R') { $re = $args[$i + 1] }; if ($args[$i] -eq '-L') { $l = $args[$i + 1] } }
'Test project x'
$n = 0
foreach ($e in 'flora', 'tools.lint', 'renderer.1@gpu;config_invariant', 'engine_view.1@gpu', 'engine_cli.gpu@gpu;e2e', 'water.2@gpu') {
  $name, $labels = $e -split '@', 2
  if ($name -cnotmatch $re) { continue }
  if ($l -and -not @("$labels" -split ';' | Where-Object { $_ -match $l }).Count) { continue }
  $n++; "  Test #${n}: $name"
}
''; "Total Tests: $n"
'@
  Write-Text (Join-Path $splb 'CMakeCache.txt') "CMAKE_CTEST_COMMAND:INTERNAL=$(Join-Path $fx 'ctest-split.ps1')`n"
  Test-That 'the split line''s halves: the device tests less the configuration-invariant ones, and everything else; a tree that cannot list runs whole (T286)' {
    $p = Get-SplitPlan -Builds ([ordered]@{ 'msvc-minimal' = $splb; 'msvc-no-ecs' = (Join-Path $fx 'no-such-build') }) -Filters @{ 'msvc-minimal' = '' }
    $m = $p['msvc-minimal']; $n = $p['msvc-no-ecs']
    -not $m.Fallback -and (@($m.DeviceNames) -join ',') -eq 'engine_view.1,engine_cli.gpu,water.2' -and (@($m.CpuNames) -join ',') -eq 'flora,tools.lint,renderer.1' -and
      $m.Device -eq '^(engine_view\.1|engine_cli\.gpu|water\.2)$' -and 'engine_view.1' -match $m.Device -and 'engine_view.12' -notmatch $m.Device -and
      'engine_viewx1' -notmatch $m.Device -and 'renderer.1' -match $m.Cpu -and 'water.2' -notmatch $m.Cpu -and
      $n.Fallback -match 'could not be listed' -and -not $n.Cpu -and -not $n.Device -and (ConvertTo-NameFilter @()) -eq ''
  }
  Test-That 'under a reach each half is the reach''s tests alone, and a half with none is empty (T286)' {
    $a = (Get-SplitPlan -Builds ([ordered]@{ 'msvc-minimal' = $splb }) -Filters @{ 'msvc-minimal' = '^(water\.2|flora)$' })['msvc-minimal']
    $b = (Get-SplitPlan -Builds ([ordered]@{ 'msvc-minimal' = $splb }) -Filters @{ 'msvc-minimal' = '^(flora)$' })['msvc-minimal']
    $z = (Get-SplitPlan -Builds ([ordered]@{ 'msvc-minimal' = $splb }) -Filters @{ 'msvc-minimal' = '^(nothing)$' })['msvc-minimal']
    $a.Device -eq '^(water\.2)$' -and $a.Cpu -eq '^(flora)$' -and $b.Device -eq '' -and $b.Cpu -eq '^(flora)$' -and -not $b.Fallback -and
      $z.Fallback -eq 'its filter lists no test here'
  }
  # A ctest that counts a test it does not name: the unnamed one would be in neither half.
  $splshort = Join-Path $fx 'split-short-build'
  Write-Text (Join-Path $fx 'ctest-short.ps1') "'Test project x'; '  Test #1: flora'; ''; 'Total Tests: 2'`n"
  Write-Text (Join-Path $splshort 'CMakeCache.txt') "CMAKE_CTEST_COMMAND:INTERNAL=$(Join-Path $fx 'ctest-short.ps1')`n"
  Test-That 'a list that counts more tests than it names runs the suite whole, never split (T286)' {
    $q = (Get-SplitPlan -Builds ([ordered]@{ 'msvc-minimal' = $splshort }) -Filters @{})['msvc-minimal']
    $q.Fallback -match 'could not be listed: ctest counted 2 tests and named 1' -and -not $q.Cpu -and -not $q.Device
  }
  Test-That 'a half''s filter past the length one suite is given runs the suite whole (T286)' {
    $gm = Get-Module Gate
    $was = & $gm { $script:SplitFilterMost }
    & $gm { $script:SplitFilterMost = 20 }
    try { $c = (Get-SplitPlan -Builds ([ordered]@{ 'msvc-minimal' = $splb }) -Filters @{})['msvc-minimal'] } finally { & $gm { param($v) $script:SplitFilterMost = $v } $was }
    $c.Fallback -match 'past the 20 one suite is given' -and $was -eq 24000
  }
  Test-That 'a -Line the gate does not know is refused before anything is made (T286)' {
    $o = (Invoke-TestScript $gateScript -Root $fx -Batch x -Logs (Join-Path $base 'line-logs') -Line 'sideways').Out
    $LASTEXITCODE -eq 2 -and $o -match '-Line takes whole or split; not sideways' -and -not (Test-Path -LiteralPath (Join-Path $base 'line-logs'))
  }
  # ---- T292: a run's pipeline cache: what the directory holds, and the refusals ----------------------
  $digits = '0a1' * 9   # a part's 27 hexadecimal digits
  Test-That 'a run''s pipeline cache is counted: every byte, the cache files, and the parts by their exact name; one that is not there says why (T292)' {
    $pcd = Join-Path $fx 'pipeline-cache'
    $bin = '10de-2b85-9b460000.bin'
    foreach ($n in $bin, "$bin.part-$digits", "$bin.part-$digits.77.3.tmp", "$bin.part-$($digits)0", "$bin.part-$($digits.ToUpperInvariant())") { Write-Text (Join-Path $pcd "engine_water_tests/$n") '0123456789' }
    Write-Text (Join-Path $pcd "engine_view_tests/$bin") '01234'
    $r = Get-PipelineCacheRecord -Directory $pcd
    $gone = Get-PipelineCacheRecord -Directory (Join-Path $fx 'no-such-cache')
    # On a file system that keeps no case, the name in capitals is the first part's own file.
    $written = @(Get-ChildItem -LiteralPath $pcd -Recurse -File).Count
    $written -ge 5 -and $r.bytes -eq (10 * ($written - 1) + 5) -and $r.files -eq 2 -and $r.part_files -eq 1 -and $r.why -eq '' -and
      $gone.bytes -eq 0 -and $gone.files -eq 0 -and $gone.why -ne ''
  } { Get-PipelineCacheRecord -Directory (Join-Path $fx 'pipeline-cache'); Get-ChildItem -LiteralPath (Join-Path $fx 'pipeline-cache') -Recurse -File | ForEach-Object { $_.Name } }
  Test-That 'a -PipelineCacheFrom that is not there is refused by its name, and one without -PipelineCache is refused, before anything is made (T292)' {
    $no = Join-Path $base 'no-such-run-cache'
    $o = (Invoke-TestScript $gateScript -Root $fx -Batch x -Logs (Join-Path $base 'cache-logs') -PipelineCache -PipelineCacheFrom $no).Out; $c = $LASTEXITCODE
    $p = (Invoke-TestScript $gateScript -Root $fx -Batch x -Logs (Join-Path $base 'cache-logs') -PipelineCacheFrom $fx).Out; $cp = $LASTEXITCODE
    $c -eq 2 -and $o.Contains($no) -and $o -match 'there is no directory' -and $cp -eq 2 -and $p -match 'needs -PipelineCache beside it' -and
      -not (Test-Path -LiteralPath $no) -and -not (Test-Path -LiteralPath (Join-Path $base 'cache-logs'))
  }
  # ---- T252: the budgets' bytes, and the verdict they are carried from ------------------------------
  $bi = Join-Path $base 'budget-inputs'
  $viewName = 'engine-view' + $(if ($IsWindows) { '.exe' } else { '' })
  Write-Text (Join-Path $bi 'content/budgets/frame-budgets.json') '{"runs":[{"id":"r1","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json"}]}'
  Write-Text (Join-Path $bi 'content/test-scenes/s/scene.json') '{"meshes":[{"file":"../../samples/m/m.gltf"},{"file":"absent.glb"}],"note":"a sentence, not a file."}'
  Write-Text (Join-Path $bi 'content/test-scenes/s/path.json') '{"keys":[]}'
  Write-Text (Join-Path $bi 'content/samples/m/m.gltf') '{"buffers":[{"uri":"m.bin"}],"images":[{"uri":"data:image/png;base64,AAAA"}]}'
  Write-Text (Join-Path $bi 'content/samples/m/m.bin') 'mesh bytes'
  $noView = Get-BudgetInputs -Root $bi
  Write-Text (Join-Path $bi "build/msvc-release/bin/$viewName") 'view bytes'
  $in1 = Get-BudgetInputs -Root $bi
  $in1b = Get-BudgetInputs -Root $bi
  Write-Text (Join-Path $bi 'content/samples/m/m.bin') 'other mesh bytes'
  $in2 = Get-BudgetInputs -Root $bi
  Test-That 'the budgets'' inputs: the binary, the budget file, each scene and path and what they name, by bytes; no binary, nothing to carry by (T252)' {
    -not $noView.carryable -and ($noView.why -join ' ') -match 'no release engine-view' -and $in1.carryable -and
      $in1.files.Contains('content/samples/m/m.bin') -and $in1.files.Contains('content/test-scenes/s/path.json') -and $in1.files.Contains("build/msvc-release/bin/$viewName") -and
      -not $in1.files.Contains('content/test-scenes/s/absent.glb') -and $in1.digest -ne $in2.digest -and $in1.digest -eq $in1b.digest -and
      $in2.digest -eq (Get-BudgetInputs -Root $bi).digest
  }
  # The occupancy list is not a budget's input (T260's read): editing it keeps the digest, editing a
  # budget changes it.
  $budgetFile = Join-Path $bi 'content/budgets/frame-budgets.json'
  $budgetText = Get-Content -LiteralPath $budgetFile -Raw
  Write-Text $budgetFile '{"occupancy":[{"id":"o1","run":"r1","width":3840}],"runs":[{"id":"r1","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json"}]}'
  $inOcc1 = Get-BudgetInputs -Root $bi
  Write-Text $budgetFile '{"occupancy":[{"id":"o1","run":"r1","width":1920,"duration_s":4}],"runs":[{"id":"r1","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json"}]}'
  $inOcc2 = Get-BudgetInputs -Root $bi
  Write-Text $budgetFile '{"occupancy":[{"id":"o1","run":"r1","width":1920,"duration_s":4}],"runs":[{"id":"r1","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json","width":64}]}'
  $inOcc3 = Get-BudgetInputs -Root $bi
  Write-Text $budgetFile $budgetText
  Test-That 'the budgets'' digest: an edit to the occupancy list keeps it, an edit to a run changes it (T260''s read)' {
    $inOcc1.carryable -and $inOcc1.digest -eq $inOcc2.digest -and $inOcc2.digest -ne $inOcc3.digest -and
      $inOcc1.files.Contains('content/budgets/frame-budgets.json') -and $inOcc1.digest -eq $in2.digest -and $in2.digest -eq (Get-BudgetInputs -Root $bi).digest
  }
  Test-That 'the budgets'' inputs name the judge and the modules it imports that shape a verdict: frame-budget.ps1, FrameBudget.psm1, BoardPower.psm1 (T252, T257)' {
    $in1.files.Contains('tools/frame-budget.ps1') -and $in1.files.Contains('tools/lib/FrameBudget.psm1') -and $in1.files.Contains('tools/lib/BoardPower.psm1')
  }
  Test-That 'the device line names the session''s state, which selects the budget rows (T252, S4)' {
    -not $IsWindows -or $in1.device -match '(^|; )session (locked|unlocked)$'
  }
  # ---- T258: a binary's digest past its build stamp, over stand-in PE images ------------------------
  # A PE32+ image of three sections as MSVC lays one out: .text (the code), .rdata (a debug directory
  # with a CodeView record and a reproducible link's hash record, and the PDB's path) and .stamp (the
  # dirty byte and the commit, cmake/WriteBuildStamp.cmake). What the linker derives from the whole
  # image (the time stamp, the checksum, the signature, the hash record) is a function of $Link, so
  # "another link" and "another commit" each move them as /Brepro would.
  $newPe = { param([string]$Path, [byte]$Code, [string]$Commit, [bool]$Dirty, [int]$Link, [string]$Pdb = 'D:\t\engine-view.pdb', [int]$StampSize = 48, [int]$Stamps = 1)
    $b = New-Object byte[] 0x800
    $put32 = { param($o, $v) [BitConverter]::GetBytes([uint32]$v).CopyTo($b, $o) }
    $put16 = { param($o, $v) [BitConverter]::GetBytes([uint16]$v).CopyTo($b, $o) }
    $b[0] = 0x4D; $b[1] = 0x5A; & $put32 0x3C 0x40
    [Text.Encoding]::ASCII.GetBytes("PE`0`0").CopyTo($b, 0x40)
    & $put16 0x44 0x8664; & $put16 0x46 (2 + $Stamps); & $put32 0x48 (0x5F000000 + $Link); & $put16 0x54 0xF0; & $put16 0x56 0x22
    $opt = 0x58
    & $put16 $opt 0x20b; & $put32 ($opt + 64) (0x1000 + $Link); & $put32 ($opt + 108) 16
    & $put32 ($opt + 112 + 8 * 6) 0x2000; & $put32 ($opt + 112 + 8 * 6 + 4) 56
    $sec = { param($i, $name, $va, $raw, $vsize = 0x200)
      $s = 0x148 + 40 * $i
      [Text.Encoding]::ASCII.GetBytes($name).CopyTo($b, $s)
      & $put32 ($s + 8) $vsize; & $put32 ($s + 12) $va; & $put32 ($s + 16) 0x200; & $put32 ($s + 20) $raw }
    & $sec 0 '.text' 0x1000 0x200; & $sec 1 '.rdata' 0x2000 0x400; & $sec 2 '.stamp' 0x3000 0x600 $StampSize
    if ($Stamps -gt 1) { & $sec 3 '.stamp' 0x4000 0x600 48 }
    for ($i = 0; $i -lt 0x200; $i++) { $b[0x200 + $i] = [byte](($Code + $i) % 251) }
    # Two debug entries at the start of .rdata: CodeView (2) at 0x440, the hash record (16) at 0x480.
    foreach ($e in @(@(0, 2, 0x440, 24 + $Pdb.Length + 1), @(1, 16, 0x480, 36))) {
      $at = 0x400 + 28 * $e[0]
      & $put32 ($at + 4) (0x5F000000 + $Link); & $put32 ($at + 12) $e[1]; & $put32 ($at + 16) $e[3]
      & $put32 ($at + 20) (0x2000 + $e[2] - 0x400); & $put32 ($at + 24) $e[2] }
    [Text.Encoding]::ASCII.GetBytes('RSDS').CopyTo($b, 0x440)
    for ($i = 0; $i -lt 20; $i++) { $b[0x444 + $i] = [byte](($Link * 7 + $i) % 256) }
    [Text.Encoding]::ASCII.GetBytes($Pdb).CopyTo($b, 0x458)
    & $put32 0x480 32; for ($i = 0; $i -lt 32; $i++) { $b[0x484 + $i] = [byte](($Link * 13 + $i) % 256) }
    $b[0x600] = if ($Dirty) { [byte][char]'1' } else { [byte][char]'0' }
    [Text.Encoding]::ASCII.GetBytes($Commit).CopyTo($b, 0x601)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null
    [IO.File]::WriteAllBytes($Path, $b) }
  $pe = Join-Path $base 'pe'
  $commitA = 'a' * 40; $commitB = 'b' * 40
  & $newPe (Join-Path $pe 'link1.exe') 7 $commitA $false 1
  & $newPe (Join-Path $pe 'link2.exe') 7 $commitA $false 2
  & $newPe (Join-Path $pe 'page.exe') 7 $commitB $false 3
  & $newPe (Join-Path $pe 'dirty.exe') 7 $commitB $true 4
  & $newPe (Join-Path $pe 'source.exe') 8 $commitB $false 5
  & $newPe (Join-Path $pe 'tree.exe') 7 $commitA $false 1 'D:\u\engine-view.pdb'
  $dg = @{}
  foreach ($n in 'link1', 'link2', 'page', 'dirty', 'source', 'tree') { $dg[$n] = Get-BinaryDigest -Path (Join-Path $pe "$n.exe") }
  $plain = Get-BinaryDigest -Path (Join-Path $bi "build/msvc-release/bin/$viewName")
  Test-That 'a binary''s digest: two links of one tree give one digest, whatever the link stamped of its own (T258)' {
    $dg.link1.Form -eq 'pe-past-stamp' -and $dg.link1.Sha256 -eq $dg.link2.Sha256 -and
      (Get-FileHash -LiteralPath (Join-Path $pe 'link1.exe')).Hash -ne (Get-FileHash -LiteralPath (Join-Path $pe 'link2.exe')).Hash
  }
  Test-That 'a commit that changes only a page, a test or a script gives the same digest, and the stamp still names each commit (T258)' {
    $dg.page.Sha256 -eq $dg.link1.Sha256 -and $dg.dirty.Sha256 -eq $dg.link1.Sha256 -and
      $dg.link1.Stamp -eq $commitA -and $dg.page.Stamp -eq $commitB -and $dg.dirty.Stamp -eq "$commitB dirty"
  }
  Test-That 'a commit that changes one engine source gives another digest, and so does another tree''s PDB path (T258)' {
    $dg.source.Sha256 -ne $dg.page.Sha256 -and $dg.tree.Sha256 -ne $dg.link1.Sha256
  }
  # One byte changed beside each run the digest skips, or in the code, is another digest: the code's
  # first and last byte, the COFF header's after its time stamp, the optional header's after its
  # checksum, a debug entry's after its time stamp, the PDB path's first, the hash record's length,
  # the last byte before the stamp's section and the first of its padding (its 49th).
  $link1 = Join-Path $pe 'link1.exe'
  $unmoved = @(foreach ($flipAt in 0x200, 0x3FF, 0x4C, 0x9C, 0x408, 0x458, 0x480, 0x5FF, 0x630) {
      $flipBytes = [IO.File]::ReadAllBytes($link1); $flipBytes[$flipAt] = $flipBytes[$flipAt] -bxor 0x5A
      $flipPath = Join-Path $pe "flip-$flipAt.exe"; [IO.File]::WriteAllBytes($flipPath, $flipBytes)
      $flipDigest = Get-BinaryDigest -Path $flipPath
      if ($flipDigest.Form -ne 'pe-past-stamp' -or $flipDigest.Sha256 -eq $dg.link1.Sha256) { $flipAt } })
  Test-That 'one byte changed beside each field the digest skips, or in the code, is another digest (T258)' { $unmoved.Count -eq 0 }
  # A stamp that is not the one 48-byte section the build writes skips nothing: the file as it is.
  & $newPe (Join-Path $pe 'wide1.exe') 7 $commitA $false 1 -StampSize 0x200
  & $newPe (Join-Path $pe 'wide2.exe') 7 $commitA $false 2 -StampSize 0x200
  & $newPe (Join-Path $pe 'twice.exe') 7 $commitA $false 1 -Stamps 2
  [IO.File]::WriteAllBytes((Join-Path $pe 'cut.exe'), [IO.File]::ReadAllBytes($link1)[0..0x41F])
  $odd = @{}
  foreach ($oddName in 'wide1', 'wide2', 'twice', 'cut') { $odd[$oddName] = Get-BinaryDigest -Path (Join-Path $pe "$oddName.exe") }
  Test-That 'a .stamp of another size, two of them, or a cut image is hashed as it is, naming no stamp (T258)' {
    @($odd.Values | Where-Object { $_.Form -ne 'bytes' -or $_.Stamp -ne '' }).Count -eq 0 -and $odd.wide1.Sha256 -ne $odd.wide2.Sha256 -and
      @(foreach ($oddName in $odd.Keys) { if ($odd[$oddName].Sha256 -ne (Get-FileHash -LiteralPath (Join-Path $pe "$oddName.exe") -Algorithm SHA256).Hash.ToLowerInvariant()) { $oddName } }).Count -eq 0
  }
  Test-That 'a file that is no PE image is its plain SHA-256 and names no stamp (T258)' {
    $plain.Form -eq 'bytes' -and $plain.Stamp -eq '' -and
      $plain.Sha256 -eq (Get-FileHash -LiteralPath (Join-Path $bi "build/msvc-release/bin/$viewName") -Algorithm SHA256).Hash.ToLowerInvariant()
  }
  # The budgets' inputs over a stand-in engine-view: its digest past the stamp, the stamp beside it.
  $biPe = Join-Path $base 'budget-inputs-pe'
  Copy-Item -LiteralPath (Join-Path $bi 'content') -Destination (Join-Path $biPe 'content') -Recurse
  $peView = Join-Path $biPe "build/msvc-release/bin/$viewName"
  & $newPe $peView 7 $commitA $false 1
  $inA = Get-BudgetInputs -Root $biPe
  & $newPe $peView 7 $commitB $false 3
  $inB = Get-BudgetInputs -Root $biPe
  & $newPe $peView 8 $commitB $false 5
  $inC = Get-BudgetInputs -Root $biPe
  Test-That 'the budgets'' digest carries across a commit that changes no engine source and not across one that does, and names each binary''s commit beside it (T258)' {
    $inA.carryable -and $inA.digest -eq $inB.digest -and $inB.digest -ne $inC.digest -and
      $inA.stamps["build/msvc-release/bin/$viewName"] -eq $commitA -and $inB.stamps["build/msvc-release/bin/$viewName"] -eq $commitB
  }
  # Two stand-in trees of one source, each with its own link and commit (T315). A release app names
  # its PDB by file name (cmake/EngineBuildStamp.cmake), so these images differ only in what the
  # digest reads past; with each tree's full path in the record, as the link wrote it before, they do
  # not agree. It holds the digest's half: that a real link writes the bare name is engine_content's
  # pdb_name_tests.cpp, and no case links two real trees.
  $treeDigest = { param([string]$Name, [string]$Commit, [int]$Link, [string]$Pdb)
    $treeRoot = Join-Path $base $Name
    Copy-Item -LiteralPath (Join-Path $bi 'content') -Destination (Join-Path $treeRoot 'content') -Recurse
    & $newPe (Join-Path $treeRoot "build/msvc-release/bin/$viewName") 7 $Commit $false $Link $Pdb
    Get-BudgetInputs -Root $treeRoot }
  $bare1 = & $treeDigest 'tree-bare-1' $commitA 11 'engine-view.pdb'
  $bare2 = & $treeDigest 'tree-bare-2' $commitB 12 'engine-view.pdb'
  $full1 = & $treeDigest 'tree-full-1' $commitA 11 'D:\t\engine-view.pdb'
  $full2 = & $treeDigest 'tree-full-2' $commitB 12 'D:\u\engine-view.pdb'
  Test-That 'two stand-in trees give one budgets'' digest where each stand-in image names its PDB by file name, and two where it names a path (T315)' {
    $bare1.carryable -and $bare2.carryable -and $bare1.digest -eq $bare2.digest -and
      $full1.carryable -and $full2.carryable -and $full1.digest -ne $full2.digest -and
      (Get-FileHash -LiteralPath (Join-Path $base "tree-bare-1/build/msvc-release/bin/$viewName")).Hash -ne
      (Get-FileHash -LiteralPath (Join-Path $base "tree-bare-2/build/msvc-release/bin/$viewName")).Hash
  }
  $cv = Join-Path $base 'carry-verdicts'
  $mk = { param($name, $ended, $state, $digest, $carryable = $true)
    Write-Text (Join-Path $cv "$name-gate.verdict.json") (@{ batch = $name; ended = $ended; budgets = @{ state = $state; inputs = @{ digest = $digest; carryable = $carryable } }; steps = @{ budgets = 0 } } | ConvertTo-Json -Depth 6)
    Join-Path $cv "$name-gate.verdict.json" }
  $older = & $mk 'old' '2026-11-30T01:00:00' 'green' 'd1'
  $newer = & $mk 'new' '2026-11-30T02:00:00' 'red' 'd1'
  $undecided = & $mk 'busy' '2026-11-30T03:00:00' 'inconclusive' 'd1'
  $other = & $mk 'other' '2026-11-30T04:00:00' 'green' 'd2'
  $changed = & $mk 'moved' '2026-11-30T05:00:00' 'green' 'd1' $false
  Test-That 'a carry takes the newest decided verdict of the same digest, red as surely as green, and never an undecided one or one whose inputs moved as it flew (T252)' {
    $c = Find-BudgetCarry -Digest 'd1' -Paths @($older, $newer, $undecided, $other, $changed)
    $c.Path -eq $newer -and $c.State -eq 'red' -and $c.Sources[0].batch -eq 'new' -and
      $null -eq (Find-BudgetCarry -Digest 'd3' -Paths @($older, $newer)) -and $null -eq (Find-BudgetCarry -Digest 'd1' -Paths @($undecided, $changed))
  }
  $redOld = & $mk 'redold' '2026-11-30T00:30:00' 'red' 'd4'
  $greenNew = & $mk 'greennew' '2026-11-30T06:00:00' 'green' 'd4'
  Test-That 'verdicts of one digest that disagree carry the red, never a later green of the same bytes (T252, S3)' {
    $c = Find-BudgetCarry -Digest 'd4' -Paths @($greenNew, $redOld)
    $c2 = Find-BudgetCarry -Digest 'd4' -Paths @($redOld, $greenNew)
    $c.Path -eq $redOld -and $c.State -eq 'red' -and $c2.Path -eq $redOld -and (Find-BudgetCarry -Digest 'd4' -Paths @($greenNew)).State -eq 'green'
  }
  # A re-gate of the same -Batch: the verdict was written as x-gate.verdict.json and set aside.
  $aside = Join-Path $cv 'x-gate.verdict.previous-20261130-010000-000.json'
  Write-Text $aside (@{ batch = 'x'; started = '2026-11-30T00:00:00'; ended = '2026-11-30T01:00:00'; budgets = @{ state = 'green'; inputs = @{ digest = 'd5'; carryable = $true } }
                        sources = @{ budgets = @(@{ verdict = (Join-Path $cv 'x-gate.verdict.json'); batch = 'x'; started = '2026-11-30T00:00:00'; ended = '2026-11-30T01:00:00' }) } } | ConvertTo-Json -Depth 6)
  Test-That 'a carry from a set-aside verdict names the file as it is found, not the name this run is about to write (T252, S2)' {
    $c = Find-BudgetCarry -Digest 'd5' -Paths @($aside)
    $c.Sources[0].verdict -eq $aside -and $c.Sources[0].batch -eq 'x'
  }
  $rep = { param($name, $json) $p = Join-Path $cv "$name-report.json"; Write-Text $p $json; $p }
  Test-That 'only a quiet over is a red of its bytes: a failed, malformed or unreadable flight, or none, is not carried (T252, M1)' {
    (Get-BudgetRedWhy -Path (& $rep 'over' '[{"Id":"r1","Verdict":"over"},{"Id":"r2","Verdict":"pass"}]')) -eq '' -and
      (Get-BudgetRedWhy -Path (& $rep 'failed' '[{"Id":"r1","Verdict":"over"},{"Id":"r2","Verdict":"failed"}]')) -match 'did not measure: r2 failed' -and
      (Get-BudgetRedWhy -Path (& $rep 'malformed' '{"Id":"r1","Verdict":"malformed"}')) -match 'r1 malformed' -and
      (Get-BudgetRedWhy -Path (& $rep 'reconstructed' '[{"Id":"r1","Verdict":"reconstructed"}]')) -match 'r1 reconstructed' -and
      (Get-BudgetRedWhy -Path (& $rep 'allpass' '[{"Id":"r1","Verdict":"pass"}]')) -match 'no run over' -and
      (Get-BudgetRedWhy -Path (& $rep 'torn' '[{"Id":')) -match 'could not be read' -and
      (Get-BudgetRedWhy -Path (Join-Path $cv 'no-report.json')) -match 'no report'
  }
  Test-That 'a red by a pair is a red of its bytes as a quiet over is, and a run a pair completed is no reason to refuse a quiet over its carry (T253)' {
    (Get-BudgetRedWhy -Path (& $rep 'pair-over' '[{"Id":"r1","Verdict":"pair-over"},{"Id":"r2","Verdict":"pass"}]')) -eq '' -and
      (Get-BudgetRedWhy -Path (& $rep 'over-paired' '[{"Id":"r1","Verdict":"over"},{"Id":"r2","Verdict":"paired"}]')) -eq ''
  }
  # A pair's red is keyed by the kept binary as well as the digest: carried by a gate that pairs
  # against the same binary or against none, passed over by one that pairs against another.
  $pairRed = Join-Path $cv 'pairred-gate.verdict.json'
  Write-Text $pairRed (@{ batch = 'pairred'; ended = '2026-11-30T07:00:00'; budgets = @{ state = 'red'; inputs = @{ digest = 'd6'; carryable = $true }
                          red_by_pair = @{ runs = @('r1'); engine_view_sha256 = 'AAAA1111' } }; steps = @{ budgets = 1 } } | ConvertTo-Json -Depth 6)
  $greenBefore = & $mk 'greenbefore' '2026-11-30T06:30:00' 'green' 'd6'
  Test-That 'a pair''s red is carried by a gate of the same digest against the same kept binary, or against none (T253)' {
    (Find-BudgetCarry -Digest 'd6' -Paths @($greenBefore, $pairRed) -KeptSha 'aaaa1111').Path -eq $pairRed -and
      (Find-BudgetCarry -Digest 'd6' -Paths @($greenBefore, $pairRed)).Path -eq $pairRed
  }
  Test-That 'and passed over by one that pairs against another binary, which flies the pair again (T253)' {
    (Find-BudgetCarry -Digest 'd6' -Paths @($greenBefore, $pairRed) -KeptSha 'bbbb2222').Path -eq $greenBefore -and
      (Find-BudgetCarry -Digest 'd1' -Paths @($older, $newer) -KeptSha 'bbbb2222').Path -eq $newer
  }
  Test-That 'every side-by-side row of an end flight''s report is read for the verdict, a CPU line''s with no floor included (T253)' {
    $pl = & $rep 'pair-lines' '[{"Id":"r1","Verdict":"busy","Pair":{"Rows":[{"Line":"cpu_ms","Stat":"median","Difference":0.015,"Floor":null,"State":"unpaired"}],"Why":""}},{"Id":"r2","Verdict":"pass","Pair":null}]'
    $rows = @(Read-BudgetPairLines -Path $pl)
    $rows.Count -eq 1 -and $rows[0].run -eq 'r1' -and $rows[0].line -eq 'cpu_ms' -and $rows[0].difference_ms -eq 0.015 -and $null -eq $rows[0].floor_ms -and $rows[0].state -eq 'unpaired'
  }
  Test-That 'the runs a pair completed are read from the end flight''s report, none from a missing or torn one (T253)' {
    $pr = & $rep 'paired-runs' '[{"Id":"r1","Verdict":"paired"},{"Id":"r2","Verdict":"pass"},{"Id":"r3","Verdict":"paired"}]'
    ((Read-BudgetPairedRuns -Path $pr) -join ',') -eq 'r1,r3' -and @(Read-BudgetPairedRuns -Path (& $rep 'paired-torn' '[{"Id":')).Count -eq 0 -and
      @(Read-BudgetPairedRuns -Path (Join-Path $cv 'no-report.json')).Count -eq 0
  }
  Write-Host ("unit part: {0:N1} s" -f $clock.Elapsed.TotalSeconds)
  }

  if ($Part -in 'all', 'unit') {
    # T260: the occupancy column's lines are one text on every machine, whatever the culture (batch
    # 81's red gate: `{0:P1}` printed `55.6 %` under a Linux container's culture and `55.6%` here).
    $occ = '{"entries":[{"id":"o1","state":"recorded","occupancy":{"tie_checked":true,"frames":3,"frame_ms":10.25,"zones":[' +
           '{"zone":"resolve","ms":5.5,"issue":{"p50":15.4},"warps":{"p50":20.6}},{"zone":"tiny","ms":0.05,"issue":{"p50":1},"warps":{"p50":1}}]}},' +
           '{"id":"o2","state":"not run","why":"the capture tool is absent: x"}]}' | ConvertFrom-Json
    $saved = [cultureinfo]::CurrentCulture
    # A comma culture made from the invariant one, since a container's pwsh may run with no named
    # cultures at all (globalization-invariant mode).
    $comma = [cultureinfo]::InvariantCulture.Clone(); $comma.NumberFormat.NumberDecimalSeparator = ','; $comma.NumberFormat.PercentDecimalSeparator = ','
    try { [cultureinfo]::CurrentCulture = $comma; $lines = @(Format-OccupancyLines $occ) } finally { [cultureinfo]::CurrentCulture = $saved }
    Test-That 'the occupancy lines: a recorded flight''s zones over 0.1 ms, a point for the decimal under a comma culture, and a flight not run with its why (T260)' {
      $lines[0] -eq 'OCCUPANCY o1: recorded: 3 frames of 10.25 ms, tie checked; resolve 5.50 ms (15% issue / 21% warps)' -and
        $lines[1] -eq 'OCCUPANCY o2: not run: the capture tool is absent: x'
    }
    # T266: a flight that waited for a quiet machine says how long and how many looks; one quiet at
    # its first look says nothing of it.
    $occ = '{"entries":[{"id":"o3","state":"recorded","quiet_wait":{"quiet":true,"seconds":61.2,"looks":3},"occupancy":{"tie_checked":true,"frames":3,"frame_ms":10.25,"zones":[' +
           '{"zone":"resolve","ms":5.5,"issue":{"p50":15.4},"warps":{"p50":20.6}}]}},' +
           '{"id":"o4","state":"recorded","quiet_wait":{"quiet":true,"seconds":0.1,"looks":1},"occupancy":{"tie_checked":true,"frames":3,"frame_ms":10.25,"zones":[]}}]}' | ConvertFrom-Json
    $lines = @(Format-OccupancyLines $occ)
    Test-That 'the occupancy lines: a flight that waited for a quiet machine says how long, one that did not says nothing of it (T266)' {
      $lines[0] -eq 'OCCUPANCY o3: recorded (after 61 s and 3 looks for a quiet machine): 3 frames of 10.25 ms, tie checked; resolve 5.50 ms (15% issue / 21% warps)' -and
        $lines[1] -eq 'OCCUPANCY o4: recorded: 3 frames of 10.25 ms, tie checked; '
    }
    # T267's reader: a figure the table does not hold (null) prints n/a, never 0%; an inconclusive
    # judgement says the machine's state that decided it (T276).
    $occ = '{"entries":[{"id":"o5","state":"recorded","occupancy":{"tie_checked":true,"frames":3,"frame_ms":null,"zones":[' +
           '{"zone":"resolve","ms":5.5,"issue":{"p50":15.4},"warps":{"p50":null}},{"zone":"trace","ms":2.0,"issue":{"p50":null},"warps":{"p50":40}}]},' +
           '"limits":{"state":"inconclusive","over":["resolve 5.500 ms over its 4.000"],"falls":[],"missing":[],"quiet":false,"quiet_why":"the flight''s summary records no quiet field"}}]}' | ConvertFrom-Json
    $lines = @(Format-OccupancyLines $occ)
    Test-That 'the occupancy lines: a null figure reads n/a, never 0%, and an inconclusive says the machine''s state (T267''s reader, T276)' {
      $lines[0] -eq 'OCCUPANCY o5: recorded: 3 frames of n/a ms, tie checked; resolve 5.50 ms (15% issue / n/a warps), trace 2.00 ms (n/a issue / 40% warps); limits inconclusive: resolve 5.500 ms over its 4.000; the machine: the flight''s summary records no quiet field'
    }
    # T327: an over flown again as a pair prints what the pair read, the column after it, and each
    # line side by side, one text under a comma culture; a figure the pair has none of reads n/a.
    $occ = '{"entries":[{"id":"o6","state":"recorded","occupancy":{"tie_checked":true,"frames":3,"frame_ms":4.6,"zones":[{"zone":"accumulate","ms":1.04,"issue":{"p50":39},"warps":{"p50":41}}]},' +
           '"limits":{"state":"red","over":["accumulate 1.040 ms over its 1.034"],"falls":[],"missing":[],"quiet":true,"quiet_why":"q"},' +
           '"pair":{"against":"the gated binary of 72280e46d03f (b88)","verdict":"busy","why":"the pair cannot settle it: accumulate issue unpaired","chain":0,"state_before":"red","state":"red",' +
           '"rows":[{"Line":"accumulate","Stat":"ms","Previous":[1.04,1.039],"Tip":[1.041,1.042],"Difference":0.002,"Floor":0.0512,"State":"within"},' +
           '{"Line":"accumulate","Stat":"issue","Previous":[39,40],"Tip":[39,38],"Difference":-1,"Floor":null,"State":"unpaired"}]}}]}' | ConvertFrom-Json
    try { [cultureinfo]::CurrentCulture = $comma; $lines = @(Format-OccupancyLines $occ) } finally { [cultureinfo]::CurrentCulture = $saved }
    Test-That 'the occupancy lines: a pair says what it read, the column after it and each line side by side, a point for the decimal under a comma culture (T327)' {
      $lines.Count -eq 4 -and
        $lines[1] -eq 'OCCUPANCY o6 pair against the gated binary of 72280e46d03f (b88): busy, the column red (the limit read red); the pair cannot settle it: accumulate issue unpaired' -and
        $lines[2] -eq 'OCCUPANCY o6 pair: accumulate ms previous 1.040, 1.039; tip 1.041, 1.042; tip - previous 0.002, floor 0.051: within' -and
        $lines[3] -eq 'OCCUPANCY o6 pair: accumulate issue previous 39.000, 40.000; tip 39.000, 38.000; tip - previous -1.000, floor n/a: unpaired'
    } { $lines }
    # T327: the occupancy's chains ride in the budgets' map as `occupancy:<id>`; a carried map's
    # occupancy keys are dropped, the budgets' own kept, and a gate that paired nothing changes nothing.
    # A chain is taken only for an entry whose pair read paired and left its column green: a quiet
    # over's red with a paired pair never lengthens a chain, whatever the step's map says.
    $entryJson = { param([string]$id, [string]$verdict, [string]$before, [string]$state) '{"id":"' + $id + '","state":"recorded","pair":{"verdict":"' + $verdict + '","state_before":"' + $before + '","state":"' + $state + '","chain":0}}' }
    $occOk = ('{"entries":[' + (& $entryJson 'static-4k-rt-bounce' 'paired' 'inconclusive' 'green') + '],"pair_chains":{"static-4k-rt-bounce":1}}') | ConvertFrom-Json
    $occQuiet = ('{"entries":[' + (& $entryJson 'static-4k-rt-bounce' 'paired' 'red' 'red') + '],"pair_chains":{"static-4k-rt-bounce":1}}') | ConvertFrom-Json
    $m = Merge-OccupancyPairChains -Chains ('{"erg":2,"occupancy:old":3}' | ConvertFrom-Json) -Occupancy ([ordered]@{ entries = @($occOk.entries); pair_chains = [ordered]@{ 'static-4k-rt-bounce' = 1 } })
    $m2 = Merge-OccupancyPairChains -Chains ('{"erg":2,"occupancy:old":3}' | ConvertFrom-Json) -Occupancy ('{"pair_chains":{}}' | ConvertFrom-Json)
    $m3 = Merge-OccupancyPairChains -Chains ([ordered]@{ erg = 1 }) -Occupancy ([ordered]@{ recorded = 'skipped' })
    $mq = Merge-OccupancyPairChains -Chains ('{"erg":2}' | ConvertFrom-Json) -Occupancy ([ordered]@{ entries = @($occQuiet.entries); pair_chains = $occQuiet.pair_chains })
    $mapText = { param($x) if ($null -eq $x) { 'null' } else { (@($x.Keys | ForEach-Object { "${_}=$($x[$_])" }) -join ',') } }
    Test-That 'the occupancy''s chains of pairs ride in the budgets'' map as occupancy:<id>; a carried one is dropped; nothing paired changes nothing; a quiet red with a paired pair writes none (T327)' {
      (& $mapText $m) -eq 'erg=2,occupancy:static-4k-rt-bounce=1' -and (& $mapText $m2) -eq 'erg=2' -and $null -eq $m3 -and $null -eq $mq
    } { "busy over paired: $(& $mapText $m); nothing paired, a carried key: $(& $mapText $m2); skipped: $(& $mapText $m3); quiet red paired: $(& $mapText $mq)" }
    # T327: why the column is red, for the gate's `OCCUPANCY RED:` line: a quiet over whose pair read
    # paired stays red and says the merge is the owner's; a pair-over says the tip is dearer.
    $whyQuiet = Get-OccupancyRedWhy $occQuiet
    $whyOver = Get-OccupancyRedWhy (('{"entries":[' + (& $entryJson 'o' 'pair-over' 'inconclusive' 'red') + ']}') | ConvertFrom-Json)
    $whyPlain = Get-OccupancyRedWhy ('{"entries":[{"id":"o","state":"recorded","pair":null}]}' | ConvertFrom-Json)
    Test-That 'the red line: a quiet over red whatever its paired pair, the merge the owner''s; a steady pair dearer; a quiet over with no pair (T327)' {
      $whyQuiet -eq 'a pass past its limit on a quiet machine, red whatever its pair against the kept binary read (static-4k-rt-bounce paired): a quiet over is not turned green by a pair, so the merge is the owner''s' -and
        $whyOver -eq 'a steady pair says a pass costs the tip more than the kept binary' -and $whyPlain -eq 'a pass past its limit on a quiet machine'
    } { "quiet paired: $whyQuiet"; "pair-over: $whyOver"; "no pair: $whyPlain" }
    $rawDir = Join-Path $base 'raw-unit'; New-Item -ItemType Directory -Force -Path (Join-Path $rawDir 'a') | Out-Null
    foreach ($n in 'a/profile.nsys-rep', 'a/profile.jsonl', 'a/profile.sqlite', 'a/x.qdstrm', 'a/frames.jsonl', 'a/read.txt', 'a/occupancy.json', 'a/power.csv') { Set-Content -LiteralPath (Join-Path $rawDir $n) 'x' -NoNewline }
    $gone = @(Remove-CaptureRaw -Dir $rawDir)
    Test-That 'the raw capture files are the report, the export, the database and a stream; the records, the read and the table stay (T260)' {
      (@($gone | ForEach-Object { $_.Name -replace '\\', '/' } | Sort-Object) -join ',') -eq 'a/profile.jsonl,a/profile.nsys-rep,a/profile.sqlite,a/x.qdstrm' -and
        @($gone | Where-Object { $_.Bytes -ne 1 -or $_.Left }).Count -eq 0 -and @(Get-ChildItem -LiteralPath $rawDir -Recurse -File).Count -eq 4 -and
        @(Remove-CaptureRaw -Dir (Join-Path $base 'no-such-dir')).Count -eq 0
    }
    Write-Text (Join-Path $rawDir 'report.json') '[{"Id":"r1","Verdict":"pass","BoardPower":{"count":3,"watts":{"median":412.5},"absent":""}},{"Id":"r2","Verdict":"pass","BoardPower":{"count":0,"watts":null,"absent":"not sampled"}}]'
    $bp = Read-BudgetBoardPower -Path (Join-Path $rawDir 'report.json')
    Test-That 'the budgets'' watts by run from a report, and nothing from a missing one (T259)' {
      $bp['r1'].watts.median -eq 412.5 -and $bp['r2'].absent -eq 'not sampled' -and (Read-BudgetBoardPower -Path (Join-Path $rawDir 'none.json')).Count -eq 0
    }
  }
  if ($Part -in 'all', 'scenarios') {
  $scenarioClock = [Diagnostics.Stopwatch]::StartNew()
  # ---- a batch's gate, green, with each second look ----------------------------------------------
  $repo = Join-Path $base 'repo'
  New-GateRepo $repo
  $wave = @('msvc-debug', 'msvc-minimal', 'msvc-no-ecs')
  $green = @{
    test = @{
      'msvc-debug'   = @(@{ barrier = $wave; records = @('a:passed', 'engine_view.3:gaveup') }, @{ records = @('engine_view.3:passed') },
                         @{ records = @('renderer.1:passed', 'water:passed') })
      'msvc-minimal' = @(@{ barrier = $wave; records = @('engine_cli.npc_replay:nocase', 'engine_view.frame_loop:nocase', 'b:passed', 'tools.lint:plain') })
      'msvc-no-ecs'  = @(@{ barrier = $wave; records = @('engine_cli.npc_replay:nocase', 'engine_editor:failed', 'c:passed') }, @{ records = @('engine_editor:passed') })
      'msvc-release' = @(@{ records = @('engine_view.1:passed', 'engine_cli.gpu:passed') })
    }
    'occupancy-raw' = @('o1/profile.nsys-rep')
  }
  $g = Invoke-Gate 'batchA' $green @('-Server', 'stand-in-host')
  Test-That 'a green batch exits 0 and its verdict file says green at the tip' {
    $g.Code -eq 0 -and $g.Verdict.green -and $g.Verdict.tip -eq (Invoke-TGit $repo @('rev-parse', 'HEAD')) -and $g.Out -match 'GATE batchA exit 0 .* \| verdict written: '
  }
  Test-That 'each build is in the verdict with its one attempt and its log' {
    $b = $g.Verdict.steps.builds.'msvc-debug'
    $b.ok -and -not $b.passed_on_retry -and @($b.attempts).Count -eq 1 -and $b.attempts[0].exit -eq 0 -and (Test-Path -LiteralPath $b.attempts[0].log) -and
      @($g.Verdict.retried_builds).Count -eq 0
  }
  Test-That 'a test that gave up on the card is run once more, alone, and the verdict names it' {
    $g.Out -match 'RERUN msvc-debug engine_view\.3: passed' -and ($g.Calls -match 'dev test -Preset msvc-debug -Filter \^engine_view\\\.3\$').Count -eq 1 -and
      $g.Verdict.suites.'msvc-debug'.reruns -contains 'engine_view.3: passed'
  }
  Test-That 'a suite whose only failure is engine_editor gets that test alone once' {
    $g.Out -match 'RERUN msvc-no-ecs engine_editor: passed' -and ($g.Calls -match 'dev test -Preset msvc-no-ecs -Filter \^engine_editor\$').Count -eq 1
  }
  Test-That 'the integrity read: the give-up is answered, the by-design records of no case are named and are no fault' {
    $g.Verdict.integrity.faults -eq 0 -and ($g.Out -match 'GAVE-UP \(answered later\)') -and
      ($g.Out -match 'NO-CASE \(by design\) .*msvc-minimal.* engine_view\.frame_loop') -and ($g.Out -match 'NO-CASE \(by design\) .*msvc-no-ecs.* engine_cli\.npc_replay')
  }
  Test-That 'the waves: debug, minimal and no-ecs side by side (each waited at a barrier for the other two), then release once they have all ended' {
    # The barrier is the proof of side by side: a wave run one suite at a time would leave its first
    # suite at the barrier for good (T245: a condition, no deadline), so the gate would never end
    # here. The order after it is the gate's own sequencing (release starts only after every
    # wave-one process has exited), read from the order of the calls, which no load can reorder.
    $lastEnd = Get-CallTime $g.Calls 'test-end msvc-(debug|minimal|no-ecs) [01]$' -Last   # the suites and their second looks; the weaker card comes later
    $release = Get-CallTime $g.Calls 'test-start msvc-release 0$'
    ($g.Calls -match 'barrier-(timeout|abandoned)').Count -eq 0 -and $release -gt $lastEnd -and
      @(Get-ChildItem -LiteralPath (Join-Path $base 'state-batchA') -Filter 'started-*').Count -eq 3
  }
  Test-That 'the off-configurations run with -SkipInvariantGpu, every suite with -Jobs 3, release with the apps'' set' {
    ($g.Calls -match 'dev test -Preset msvc-minimal -Jobs 3 -SkipInvariantGpu').Count -eq 1 -and
      ($g.Calls -match 'dev test -Preset msvc-debug -Jobs 3 \|').Count -eq 1 -and
      ($g.Calls -match [regex]::Escape('dev test -Preset msvc-release -Filter ^engine_(view|editor|host|cli|content)(\.([0-9]+|gpu))?$ -Jobs 3')).Count -eq 1
  }
  Test-That 'green suites earn the listener check, the budgets and the weaker card''s set as that card' {
    ($g.Calls -match 'check-no-listeners -Preset msvc-release').Count -eq 1 -and ($g.Calls -match 'frame-budget -Preset msvc-release -WaitQuiet 120').Count -eq 1 -and
      ($g.Calls -match [regex]::Escape('dev test -Preset msvc-debug -Filter ^(renderer\.[0-9]+|water(\.[0-9]+)?|water_live\.gpu|scene_collision\.gpu|engine_cli\.gpu)$ -Jobs 3 | device=titanxp')).Count -eq 1
  }
  Test-That 'the order: the release build, then the budgets alone, then the Linux leg, the other builds and wave one (T252)' {
    $budget = Get-CallTime $g.Calls 'frame-budget'
    $budget -gt (Get-CallTime $g.Calls 'dev build -Preset msvc-release') -and $budget -lt (Get-CallTime $g.Calls 'linux-build') -and
      $budget -lt (Get-CallTime $g.Calls 'dev build -Preset msvc-debug') -and $budget -lt (Get-CallTime $g.Calls 'dev test') -and
      (@($g.Verdict.budgets.rests_on) -join ',') -eq 'front' -and $g.Verdict.budgets.flights[0].at -eq 'front'
  }
  Test-That 'the occupancy step flies after the budgets and before the Linux leg and the other builds, and its table is a recorded column (T260)' {
    $occ = Get-CallTime $g.Calls 'gpu-pass-metrics gate -Out'
    $occ -gt (Get-CallTime $g.Calls 'frame-budget') -and $occ -lt (Get-CallTime $g.Calls 'linux-build') -and $occ -lt (Get-CallTime $g.Calls 'dev build -Preset msvc-debug') -and
      $g.Verdict.occupancy.recorded -eq 'yes' -and $g.Verdict.occupancy.entries[0].state -eq 'recorded' -and $g.Verdict.occupancy.entries[0].occupancy.zones[0].ms -eq 5 -and
      $g.Out -match 'OCCUPANCY o1: recorded: 3 frames of 10\.00 ms, tie checked; resolve 5\.00 ms \(15% issue / 20% warps\)' -and
      -not $g.Verdict.states.PSObject.Properties['occupancy']
  }
  Test-That 'a raw capture file the step left is deleted by the gate and named in the verdict (T260)' {
    $left = @($g.Verdict.occupancy.raw_left_by_the_step)
    $left.Count -eq 1 -and $left[0].name -match 'o1.profile\.nsys-rep$' -and $left[0].deleted -and
      -not (Test-Path -LiteralPath (Join-Path $g.Logs 'batchA-occupancy/o1/profile.nsys-rep')) -and $g.Out -match 'OCCUPANCY raw file left by the step: .*deleted by the gate'
  }
  Test-That 'the three containers ran, each judged from its transcript' {
    @('linux-gcc-release', 'linux-clang-debug', 'linux-clang-minimal' | Where-Object { $g.Out -match "LINUX $_ exit 0: 100% tests passed" }).Count -eq 3
  }
  $serverPid = if ($g.Out -match 'server leg started detached \((\d+)\)') { [int]$Matches[1] } else { 0 }
  # Until the detached leg has ended, however long a loaded machine takes (T245: a 120 s timeout here
  # was the scenarios' other clock); the stand-in leg ends by itself.
  if ($serverPid) { Wait-Process -Id $serverPid -ErrorAction SilentlyContinue }
  Test-That 'the server leg ran detached, wrote a verdict of its own and is not part of the gate''s' {
    $sv = Get-Content -LiteralPath (Join-Path $g.Logs 'batchA-server.verdict.json') -Raw | ConvertFrom-Json
    $serverPid -gt 0 -and $sv.done -and $sv.presets.'linux-server'.ok -and ($g.Calls -match 'remote-build -Host stand-in-host -Preset linux-server -Test -Fetch').Count -eq 1 -and
      -not ($g.Verdict.red)
  }
  Test-That 'every log the gate keeps is outside the gate worktree, and the worktree gained no stray file and changed nothing' {
    @($g.Verdict.litter).Count -eq 0 -and @($g.Verdict.tree_changed).Count -eq 0 -and (Test-Path -LiteralPath (Join-Path $g.Logs 'batchA-msvc-debug-suite.log')) -and
      @(Get-ChildItem -LiteralPath $g.Logs -Filter 'batchA-msvc-debug-*LastTest-*.log').Count -eq 3
  }
  Test-That 'today''s line is the default and says nothing of a split; the weaker card keeps a console and holds log of its own beside wave one''s (T286)' {
    $g.Verdict.line -eq 'whole' -and -not $g.Verdict.PSObject.Properties['split'] -and $g.Out -notmatch '(?m)^LINE ' -and
      (Test-Path -LiteralPath (Join-Path $g.Logs 'batchA-msvc-debug-weaker-card.log')) -and
      @(Get-ChildItem -LiteralPath $g.Logs -Filter 'batchA-msvc-debug-weaker-card-LastTest-*.log').Count -eq 1 -and
      @(Get-ChildItem -LiteralPath $g.Logs -Filter 'batchA-msvc-debug-suite-LastTest-*.log').Count -eq 1
  }

  # ---- T286: the split line, the off-configurations' device tests beside release's apps ------------
  # msvc-minimal lists its tests and is split: wave one holds its CPU half (with the configuration-
  # invariant renderer.1, which needs no driver there) beside msvc-debug and msvc-no-ecs, whose ctest
  # fails, so it runs whole; wave two holds its device half beside release, each waiting at a barrier
  # for the other's run (`preset@k`); the device half's give-up is looked at again alone after wave two,
  # and the suite's one record is both halves'.
  $split = @{
    test = @{
      'msvc-debug'   = @(@{ barrier = $wave; records = @('a:passed') })
      'msvc-minimal' = @(@{ barrier = $wave; records = @('b:passed', 'tools.lint:passed', 'renderer.1:passed') },
                         @{ barrier = @('msvc-release@0'); records = @('engine_view.1:gaveup', 'water.2:passed') }, @{ records = @('engine_view.1:passed') })
      'msvc-no-ecs'  = @(@{ barrier = $wave; records = @('c:passed', 'water.2:passed') })
      'msvc-release' = @(@{ barrier = @('msvc-minimal@1'); records = @('engine_view.1:passed') })
    }
    ctest = @{ 'msvc-minimal' = @('b', 'tools.lint@tools', 'renderer.1@gpu;config_invariant', 'engine_view.1@gpu;desktop', 'water.2@gpu') }
    'ctest-fails' = @('msvc-no-ecs')
  }
  $s = Invoke-Gate 'lineSplit' $split @('-Line', 'split')
  Test-That 'the split line is green, says so in its verdict, and runs a preset whose tests cannot be listed whole (T286)' {
    $s.Code -eq 0 -and $s.Verdict.green -and $s.Verdict.line -eq 'split' -and
      $s.Verdict.split.'msvc-minimal'.first -eq 3 -and $s.Verdict.split.'msvc-minimal'.second -eq 2 -and -not $s.Verdict.split.'msvc-minimal'.fallback -and
      $s.Verdict.split.'msvc-no-ecs'.fallback -match 'could not be listed' -and
      $s.Out -match 'LINE msvc-minimal split: 3 tests in wave one, 2 device tests in wave two beside release \(engine_view\.1, water\.2\)' -and
      $s.Out -match 'LINE msvc-no-ecs runs whole in wave one: its tests could not be listed'
  }
  Test-That 'the halves are named lists: the CPU half with the invariant test in wave one, the device half in wave two, msvc-no-ecs whole (T286)' {
    ($s.Calls -match [regex]::Escape('dev test -Preset msvc-minimal -Filter ^(b|tools\.lint|renderer\.1)$ -Jobs 3 -SkipInvariantGpu |')).Count -eq 1 -and
      ($s.Calls -match [regex]::Escape('dev test -Preset msvc-minimal -Filter ^(engine_view\.1|water\.2)$ -Jobs 3 -SkipInvariantGpu |')).Count -eq 1 -and
      ($s.Calls -match 'dev test -Preset msvc-no-ecs -Jobs 3 -SkipInvariantGpu \|').Count -eq 1 -and
      @(Get-ChildItem -LiteralPath (Join-Path $base 'state-lineSplit') -Filter 'started-*').Count -eq 4
  }
  Test-That 'the device half runs beside release''s apps, each at a barrier for the other, and after every wave-one run has ended (T286)' {
    $waveOneEnd = Get-CallTime $s.Calls 'test-end msvc-(debug|no-ecs) 0$|test-end msvc-minimal 0$' -Last
    ($s.Calls -match 'barrier-(timeout|abandoned)').Count -eq 0 -and
      (Get-CallTime $s.Calls 'test-start msvc-minimal 1$') -gt $waveOneEnd -and (Get-CallTime $s.Calls 'test-start msvc-release 0$') -gt $waveOneEnd
  }
  # T291: the device half's second look also carries its tag, and the merge keeps it in the one record.
  Test-That 'a give-up in the device half is looked at alone once wave two has ended, and the suite''s record is both halves'' (T286)' {
    $m = $s.Verdict.suites.'msvc-minimal'
    $s.Out -match 'RERUN msvc-minimal engine_view\.1: passed' -and
      (Get-CallTime $s.Calls 'test-start msvc-minimal 2$') -gt (Get-CallTime $s.Calls 'test-end msvc-(release 0|minimal 1)$' -Last) -and
      $m.ok -and $m.tests -eq 5 -and $m.filter -eq '^(b|tools\.lint|renderer\.1)$ ; ^(engine_view\.1|water\.2)$' -and @($m.exits).Count -eq 3 -and
      $m.reruns -contains 'engine_view.1: passed' -and $s.Verdict.suites.'msvc-no-ecs'.tests -eq 2 -and @($s.Verdict.suites.PSObject.Properties).Count -eq 4 -and
      (Test-Path -LiteralPath (Join-Path $s.Logs 'lineSplit-msvc-minimal-device.log')) -and (Test-Path -LiteralPath (Join-Path $s.Logs 'lineSplit-msvc-minimal-suite.log')) -and
      @($m.rerun_logs).Count -eq 1 -and @($m.rerun_logs)[0].tag -eq 'device-rerun-engine_view.1' -and
      (Split-Path -Leaf @($m.rerun_logs)[0].console) -eq 'lineSplit-msvc-minimal-device-rerun-engine_view.1.log' -and
      (Test-Path -LiteralPath (Join-Path $s.Logs 'lineSplit-msvc-minimal-device-rerun-engine_view.1.log'))
  }
  # The same split, but the device half's run exits 0 and keeps no CTest log: its tests never ran,
  # and its first half's records must not stand for them.
  $splitNoLog = @{
    test = @{
      'msvc-debug'   = @(@{ barrier = $wave; records = @('a:passed') })
      'msvc-minimal' = @(@{ barrier = $wave; records = @('b:passed', 'tools.lint:passed', 'renderer.1:passed') },
                         @{ barrier = @('msvc-release@0'); nolog = $true })
      'msvc-no-ecs'  = @(@{ barrier = $wave; records = @('c:passed', 'water.2:passed') })
      'msvc-release' = @(@{ barrier = @('msvc-minimal@1'); records = @('engine_view.1:passed') })
    }
    ctest = $split.ctest
    'ctest-fails' = @('msvc-no-ecs')
  }
  $sn = Invoke-Gate 'lineSplitNoLog' $splitNoLog @('-Line', 'split', '-Skip', 'linux,budgets')
  Test-That 'a device half that kept no CTest log is red as a suite with none is, its first half''s records beside it (T286)' {
    $sn.Code -ne 0 -and -not $sn.Verdict.green -and -not $sn.Verdict.suites.'msvc-minimal'.ok -and
      $sn.Out -match 'SUITE msvc-minimal FAILED \(its device half kept no CTest log: no verdict\)' -and
      @($sn.Verdict.no_verdict) -contains 'suite msvc-minimal (device)' -and $sn.Verdict.suites.'msvc-no-ecs'.ok
  }

  # ---- verdicts that cannot lie ------------------------------------------------------------------
  $red = @{
    test = @{
      'msvc-debug'   = @(@{ records = @('a:passed', 'engine_view.1:gaveup') }, @{ records = @('engine_view.1:gaveup') })
      'msvc-minimal' = @(@{ records = @('b:passed', 'b2:failed'); exit = 0; stdout = '100% tests passed, 0 tests failed out of 2' })
      'msvc-no-ecs'  = @(@{ records = @('engine_editor:failed', 'd:failed') })
      'msvc-release' = @(@{ records = @('engine_view.1:nocase') })
    }
    'linux-silent' = 'linux-clang-debug'
  }
  $r = Invoke-Gate 'batchB' $red
  Test-That 'a red gate exits 1 and its verdict file says so' { $r.Code -eq 1 -and -not $r.Verdict.green -and $r.Out -match 'GATE batchB exit 1' }
  Test-That 'a test that gives up twice is a red suite named for it, and an unanswered give-up is an integrity fault' {
    $r.Out -match 'SUITE msvc-debug FAILED \(gave up on the card twice: engine_view\.1\)' -and ($r.Out -match 'GAVE-UP .*engine_view\.1: no later record')
  }
  Test-That 'a suite is judged by its kept log: a console that says "100% tests passed" with exit 0 over a failed record is red' {
    $r.Out -match 'SUITE msvc-minimal FAILED \(failed: b2\)'
  }
  Test-That 'engine_editor beside another failure is not run again' {
    ($r.Calls -match 'dev test -Preset msvc-no-ecs -Filter').Count -eq 0 -and $r.Out -match 'SUITE msvc-no-ecs FAILED \(failed: engine_editor, d\)'
  }
  Test-That 'a record of no case outside the three by design is an integrity fault' { $r.Out -match 'NO-CASE \S+msvc-release\S+ engine_view\.1' -and $r.Verdict.integrity.faults -ge 2 }
  Test-That 'a container that printed no CTest summary is not green, though it exited 0' { $r.Out -match 'LINUX linux-clang-debug exit 0: no CTest summary' -and ($r.Verdict.red -contains 'linux linux-clang-debug') }
  Test-That 'red suites earn no listener check and no weaker card; the budgets flew first, before any suite, and say what they found (T252)' {
    ($r.Calls -match 'check-no-listeners|device=titanxp').Count -eq 0 -and $r.Out -match 'not run: the suites are not all green' -and
      ($r.Calls -match 'frame-budget').Count -eq 1 -and $r.Verdict.states.budgets -eq 'green'
  }
  Test-That 'the Linux leg, which runs beside red suites, records what it did: red here, never "not run" (T220-L3)' {
    $r.Verdict.states.linux -eq 'red' -and $r.Verdict.states.listeners -eq 'not run' -and $r.Verdict.states.'weaker-card' -eq 'not run'
  }

  # ---- exit codes the logs do not explain --------------------------------------------------------
  $codes = @{
    test = @{
      'msvc-debug'   = @(@{ records = @('a:passed'); exit = 1 })
      'msvc-minimal' = @(@{ records = @('b:passed', 'b3:plain'); exit = 75 })
      'msvc-no-ecs'  = $suiteGreen['msvc-no-ecs']
      'msvc-release' = $suiteGreen['msvc-release']
    }
  }
  $e = Invoke-Gate 'batchE' $codes @('-Skip', 'linux')
  Test-That 'an exit of 1 over passed records is red, and so is a 75 whose logs hold no give-up (a test that never ran is no pass)' {
    $e.Code -eq 1 -and $e.Out -match 'SUITE msvc-debug FAILED \(dev\.ps1 exited 1 where its own logs hold no record that explains it\)' -and
      $e.Out -match 'SUITE msvc-minimal FAILED \(dev\.ps1 exited 75 where' -and ($e.Calls -match 'dev test -Preset msvc-minimal -Filter').Count -eq 0 -and
      $e.Out -match 'SUITE msvc-no-ecs OK' -and ($e.Verdict.red -contains 'wave 1 msvc-minimal')
  }

  # ---- builds: a pass on a retry is named, a build that fails every attempt is red ---------------
  $b = Invoke-Gate 'batchF' @{ 'build-fails' = @{ 'msvc-debug' = 1; 'msvc-minimal' = 3 }; test = @{} } @('-Skip', 'linux')
  Test-That 'a build that passed on its second attempt is green and named as a retry, with both attempts and their logs in the verdict' {
    $d = $b.Verdict.steps.builds.'msvc-debug'
    $d.ok -and $d.passed_on_retry -and @($d.attempts).Count -eq 2 -and $d.attempts[0].exit -eq 1 -and $d.attempts[1].exit -eq 0 -and
      (Test-Path -LiteralPath $d.attempts[0].log) -and ($b.Verdict.retried_builds -contains 'msvc-debug') -and $b.Out -match 'BUILD msvc-debug OK on attempt 2'
  }
  Test-That 'a build that fails all three attempts is red, and no suite runs' {
    $m = $b.Verdict.steps.builds.'msvc-minimal'
    $b.Code -eq 1 -and -not $m.ok -and @($m.attempts).Count -eq 3 -and ($b.Verdict.red -contains 'build msvc-minimal') -and
      $b.Out -match 'SUITES not run' -and ($b.Calls -match 'dev test').Count -eq 0
  }

  # ---- T400: -EarlySuites, off by default --------------------------------------------------------
  # Every scenario above and below that does not name the switch runs without it, as written before it
  # existed: batchF, just above, is red with no suite run, which the new order would have begun.
  Test-That 'without -EarlySuites every build comes before any suite, and neither the console nor the verdict holds anything of the switch''s (T400)' {
    $names = { param($o) @($o.PSObject.Properties | ForEach-Object { $_.Name }) -join ',' }
    (Get-CallTime $g.Calls 'dev test -Preset') -gt (Get-CallTime $g.Calls 'dev build -Preset msvc-no-ecs ') -and
      $g.Out -notmatch 'EarlySuites|MEMORY-SETTLE|then enough|SUITE \S+ started' -and -not $g.Verdict.PSObject.Properties['memory_checks'] -and
      @($g.Verdict.suites.PSObject.Properties | Where-Object { (& $names $_.Value) -ne 'ok,filter,tests,exits,logs,reruns,rerun_logs,failed,gave_up,incomplete' }).Count -eq 0 -and
      @($g.Verdict.steps.builds.PSObject.Properties | Where-Object { (& $names $_.Value) -ne 'ok,configure,attempts,passed_on_retry' }).Count -eq 0
  } { $g.Calls; $g.Verdict.steps.builds, $g.Verdict.suites | ConvertTo-Json -Depth 4 }
  # The old order itself, over the same run: the console's markers in sequence and the verdict's fields
  # by name and place. Both lists are read from the script as it stood before the switch.
  $mark = '(?m)^(server leg started|linux leg started|waiting for the linux leg|(?:DOCS|LINT|BUDGETS|LISTENERS) exit|OCCUPANCY done|BUILD \S+ OK|SUITE \S+ OK|RERUN \S+ \S+ alone|WAVE \d (?:start|end)|WEAKER CARD (?:start|end)|---- integrity|GATE \S+ exit \d)'
  $said = @([regex]::Matches($g.Out, $mark) | ForEach-Object { $_.Groups[1].Value })
  Test-That 'without -EarlySuites the console''s markers and the verdict''s fields are the old order''s, in their old sequence (T400)' {
    ($said -join ',') -eq (@('server leg started', 'DOCS exit', 'LINT exit', 'BUILD msvc-release OK', 'BUDGETS exit', 'OCCUPANCY done', 'linux leg started',
        'BUILD msvc-debug OK', 'BUILD msvc-minimal OK', 'BUILD msvc-no-ecs OK',
        'WAVE 1 start', 'RERUN msvc-debug engine_view.3 alone', 'SUITE msvc-debug OK', 'SUITE msvc-minimal OK', 'RERUN msvc-no-ecs engine_editor alone', 'SUITE msvc-no-ecs OK', 'WAVE 1 end',
        'WAVE 2 start', 'SUITE msvc-release OK', 'WAVE 2 end', 'LISTENERS exit', 'WEAKER CARD start', 'SUITE msvc-debug OK', 'WEAKER CARD end',
        'waiting for the linux leg', '---- integrity', 'GATE batchA exit 0') -join ',') -and
      (@($g.Verdict.PSObject.Properties | ForEach-Object { $_.Name }) -join ',') -eq ('batch,tip,reach,skip,started,green,steps,suites,no_verdict,litter,tree_changed,retried_builds,' +
        'memory_wait_timeouts,states,sources,inconclusive,budgets,occupancy,line,weaker_card,linux,integrity,server,red,ended') -and
      (@($g.Verdict.steps.PSObject.Properties | ForEach-Object { $_.Name }) -join ',') -eq 'docs,lint,budgets,builds,listeners'
  } { $said -join ','; @($g.Verdict.PSObject.Properties | ForEach-Object { $_.Name }) -join ',' }
  # The order of starts with the switch. That a suite starts beside the later builds is held by the
  # builds, each of which waits for the suite before it (a gate that built everything first would hang,
  # as at the barrier); that none starts before its own build is read from the calls, which the gate
  # sequences. A suite's settle time of half a second is waited twice, the suites at their barrier.
  $nextWaits = @{ 'msvc-minimal' = @('msvc-debug'); 'msvc-no-ecs' = @('msvc-minimal') }
  $notEarned = 'linux,listeners,budgets,weaker-card'
  $ae = Invoke-Gate 'batchAE' @{
    test = @{
      'msvc-debug'   = @(@{ barrier = $wave; records = @('a:passed') })
      'msvc-minimal' = @(@{ barrier = $wave; records = @('b:passed') })
      'msvc-no-ecs'  = @(@{ barrier = $wave; records = @('c:passed') })
      'msvc-release' = $suiteGreen['msvc-release']
    }
    'build-waits' = $nextWaits
  } @('-EarlySuites', '-SuiteSettleSeconds', '0.5', '-Skip', $notEarned)
  Test-That 'with -EarlySuites each wave-one suite starts when its own build is done, not before it and not after the builds to come, and release once they have all ended (T400)' {
    $after = @('msvc-debug', 'msvc-minimal', 'msvc-no-ecs' | Where-Object { (Get-CallTime $ae.Calls "test-start $_ 0`$") -gt (Get-CallTime $ae.Calls "build-end $_ 0`$") })
    $ae.Code -eq 0 -and $ae.Verdict.green -and @($ae.Verdict.suites.PSObject.Properties).Count -eq 4 -and
      $after.Count -eq 3 -and ($ae.Calls -match 'barrier-abandoned').Count -eq 0 -and
      (Get-CallTime $ae.Calls 'test-start msvc-debug 0$') -le (Get-CallTime $ae.Calls 'build-end msvc-minimal 0$') -and
      (Get-CallTime $ae.Calls 'test-start msvc-minimal 0$') -le (Get-CallTime $ae.Calls 'build-end msvc-no-ecs 0$') -and
      (Get-CallTime $ae.Calls 'test-start msvc-release 0$') -gt (Get-CallTime $ae.Calls 'test-end msvc-(debug|minimal|no-ecs) 0$' -Last) -and
      (@([regex]::Matches($ae.Out, '(?m)^SUITE (msvc-\S+) started \(\d+\) \d\d:\d\d:\d\d: its own build is done') | ForEach-Object { $_.Groups[1].Value }) -join ',') -eq 'msvc-debug,msvc-minimal,msvc-no-ecs'
  } { $ae.Out; $ae.Calls }
  Test-That 'its verdict gains when each build ended and each suite started, and wave one''s line is stamped with its first suite''s start (T400)' {
    $d = $ae.Verdict.suites.'msvc-debug'
    $d.started -ge $ae.Verdict.steps.builds.'msvc-debug'.ended -and $d.started -le $ae.Verdict.steps.builds.'msvc-minimal'.ended -and
      $ae.Out -match "(?m)^WAVE 1 start $([regex]::Escape(([datetime]$d.started).ToString('HH:mm:ss'))): msvc-debug, msvc-minimal, msvc-no-ecs"
  } { $ae.Verdict.steps.builds, $ae.Verdict.suites | ConvertTo-Json -Depth 4 }
  if ($IsWindows) {
    Test-That 'with -EarlySuites the memory check runs before each build attempt, a suite running or not, and the verdict holds each (T400)' {
      $checks = @($ae.Verdict.memory_checks | Where-Object { $_.before -like 'build *' })
      $order = @('msvc-release', 'msvc-debug', 'msvc-minimal', 'msvc-no-ecs')
      (@($checks | ForEach-Object { $_.before }) -join ',') -eq (@($order | ForEach-Object { "build $_ attempt 1" }) -join ',') -and
        @(0..3 | Where-Object { [datetime]::ParseExact($checks[$_].at, 'HH:mm:ss.fff', $null) -gt (Get-CallTime $ae.Calls "dev build -Preset $($order[$_]) ") }).Count -eq 0
    } { $ae.Verdict.memory_checks | ConvertTo-Json -Depth 3 }
    # The order suite started, settle, check, build. All three suites wait at their barrier until the
    # last build is done, so one is running at both later checks; the check before each build is the
    # case above. The script's own figure is read from its text, since no case waits it out.
    Test-That 'a build''s memory check right after a suite''s start is taken once that suite has run its settle time, and says how long it had run (T400)' {
      $ran = @{}; foreach ($c in $ae.Verdict.memory_checks) { $ran[$c.before] = $c.suite_running_s }
      $ran.ContainsKey('build msvc-debug attempt 1') -and $null -eq $ran['build msvc-release attempt 1'] -and $null -eq $ran['build msvc-debug attempt 1'] -and
        $ran['build msvc-minimal attempt 1'] -ge 0.5 -and $ran['build msvc-no-ecs attempt 1'] -ge 0.5 -and
        $ae.Out -match '(?s)SUITE msvc-debug started .*BUILD msvc-minimal OK .*SUITE msvc-minimal started .*BUILD msvc-no-ecs OK ' -and
        [IO.File]::ReadAllText($gateScript) -match '\[double\]\$SuiteSettleSeconds = 120,'
    } { $ae.Verdict.memory_checks | ConvertTo-Json -Depth 3 }
  }
  # A follow-up that completes a verdict this order wrote (the one above skipped every earned step),
  # itself given the switch: it runs no suite, so nothing of the switch's is done or written, and the
  # earlier verdict's own fields are folded with their records.
  $ce = Invoke-Gate 'batchCE' @{ budgets = 0 } @('-EarlySuites', '-Skip', 'linux,listeners,weaker-card', '-Completes', (Join-Path $ae.Logs 'batchAE-gate.verdict.json'))
  Test-That 'a verdict -EarlySuites wrote is completed as any other, and with -Completes the switch changes nothing and says so (T220, T400)' {
    $ce.Code -eq 0 -and $ce.Verdict.green -and $ce.Out -match '-EarlySuites changes nothing here: -Completes runs no suite' -and
      ($ce.Calls -match 'dev (docs|lint|test)|dev build -Preset (?!msvc-release)').Count -eq 0 -and ($ce.Calls -match 'frame-budget').Count -eq 1 -and
      $ce.Verdict.states.suites -eq 'green' -and $ce.Verdict.states.budgets -eq 'green' -and
      $ce.Verdict.suites.'msvc-debug'.started -eq $ae.Verdict.suites.'msvc-debug'.started -and
      -not $ce.Verdict.PSObject.Properties['memory_checks'] -and -not $ce.Verdict.steps.follow_up_build.PSObject.Properties['ended']
  } { $ce.Out; $ce.Calls }
  # The split line with the switch: each preset's halves are listed from its own build tree as it is
  # done, so a first half too starts beside the build after it, and the device half waits for wave two.
  $splitEarly = $split.Clone(); $splitEarly['build-waits'] = $nextWaits
  $se = Invoke-Gate 'lineSplitE' $splitEarly @('-Line', 'split', '-EarlySuites', '-SuiteSettleSeconds', '0', '-Skip', $notEarned)
  Test-That 'on the split line -EarlySuites starts a first half at its own build''s end and its device half beside release in wave two, one record over both that began with the first (T400)' {
    $m = $se.Verdict.suites.'msvc-minimal'
    $se.Code -eq 0 -and $se.Verdict.green -and $se.Verdict.line -eq 'split' -and
      $se.Verdict.split.'msvc-minimal'.first -eq 3 -and $se.Verdict.split.'msvc-minimal'.second -eq 2 -and $se.Verdict.split.'msvc-no-ecs'.fallback -match 'could not be listed' -and
      (Get-CallTime $se.Calls 'test-start msvc-minimal 0$') -le (Get-CallTime $se.Calls 'build-end msvc-no-ecs 0$') -and
      (Get-CallTime $se.Calls 'test-start msvc-minimal 1$') -gt (Get-CallTime $se.Calls 'test-end msvc-(debug|no-ecs|minimal) 0$' -Last) -and
      $se.Out -match '(?m)^WAVE 2 start \d\d:\d\d:\d\d: msvc-release, msvc-minimal \(device\)' -and
      $m.ok -and $m.tests -eq 5 -and @($m.exits).Count -eq 3 -and $m.started -le $se.Verdict.steps.builds.'msvc-no-ecs'.ended
  } { $se.Out }
  # A build that fails before any suite has begun: no suite runs under the new order either.
  $fe = Invoke-Gate 'batchFE' @{ 'build-fails' = @{ 'msvc-debug' = 1; 'msvc-release' = 3 }; test = @{} } @('-EarlySuites', '-SuiteSettleSeconds', '0', '-Skip', 'linux')
  Test-That 'with -EarlySuites a build that fails all three attempts before any suite has begun is red, and no suite runs, whatever builds after it (T400)' {
    $m = $fe.Verdict.steps.builds.'msvc-release'
    $fe.Code -eq 1 -and -not $m.ok -and @($m.attempts).Count -eq 3 -and ($fe.Verdict.red -contains 'build msvc-release') -and
      $fe.Verdict.steps.builds.'msvc-debug'.passed_on_retry -and $fe.Verdict.steps.builds.'msvc-no-ecs'.ok -and
      $fe.Out -match 'SUITES not run: a check or a build failed' -and ($fe.Calls -match 'dev test').Count -eq 0
  } { $fe.Out }
  # msvc-minimal's build fails while msvc-debug's suite runs: the suite's stand-in ends only once the
  # third attempt has failed, so it was running then and the gate had to wait for it.
  $late = @{
    test = @{ 'msvc-debug' = @(@{ barrier = @('build-failed-msvc-minimal@2'); records = @('a:passed') }) }
    'build-fails' = @{ 'msvc-minimal' = 3 }; 'build-waits' = @{ 'msvc-minimal' = @('msvc-debug') }
  }
  $fl = Invoke-Gate 'batchFL' $late @('-EarlySuites', '-SuiteSettleSeconds', '0', '-Skip', 'linux')
  Test-That 'a later build that fails is red by its name, the suite already begun is waited for and keeps its verdict, and no other suite starts (T400)' {
    $fl.Code -eq 1 -and -not $fl.Verdict.green -and (@($fl.Verdict.red) -join ',') -eq 'build msvc-minimal' -and
      @($fl.Verdict.steps.builds.'msvc-minimal'.attempts).Count -eq 3 -and
      (Get-CallTime $fl.Calls 'test-end msvc-debug 0$') -ge (Get-CallTime $fl.Calls 'build-end msvc-minimal 2$') -and
      $fl.Verdict.suites.'msvc-debug'.ok -and @($fl.Verdict.suites.PSObject.Properties).Count -eq 1 -and ($fl.Calls -match 'dev test').Count -eq 1 -and
      $fl.Out -match 'SUITES not run but msvc-debug, begun before a build failed: waited for, and nothing more is started' -and $fl.Out -match 'SUITE msvc-debug OK'
  } { $fl.Out }
  Test-That 'after it the builds left are still made, the states read as a failed build always did, and nothing earned runs (T400)' {
    $fl.Verdict.steps.builds.'msvc-no-ecs'.ok -and $fl.Verdict.states.builds -eq 'red' -and $fl.Verdict.states.suites -eq 'not run' -and
      $fl.Verdict.states.listeners -eq 'not run' -and ($fl.Calls -match 'check-no-listeners').Count -eq 0
  } { $fl.Verdict.states | ConvertTo-Json }
  # The same on the split line: the third build fails once two suites have begun. msvc-minimal's first half
  # is kept and its device half never starts, so its record is not a green suite's.
  $lateSplit = @{
    test = @{ 'msvc-debug' = $suiteGreen['msvc-debug']; 'msvc-minimal' = @(@{ records = @('b:passed', 'tools.lint:passed', 'renderer.1:passed') }) }
    ctest = $split.ctest; 'build-fails' = @{ 'msvc-no-ecs' = 3 }
  }
  $fs = Invoke-Gate 'lineSplitFL' $lateSplit @('-Line', 'split', '-EarlySuites', '-SuiteSettleSeconds', '0', '-Skip', 'linux,budgets')
  Test-That 'on the split line a last build that fails leaves a first half with no device half: that suite is not ok and the gate says so, and the failed preset''s suite never starts (T400)' {
    $m = $fs.Verdict.suites.'msvc-minimal'
    $fs.Code -eq 1 -and (@($fs.Verdict.red) -join ',') -eq 'build msvc-no-ecs' -and $fs.Verdict.states.suites -eq 'not run' -and
      -not $m.ok -and $m.device_half -eq 'not run' -and $m.tests -eq 3 -and $fs.Verdict.suites.'msvc-debug'.ok -and
      @($fs.Verdict.suites.PSObject.Properties).Count -eq 2 -and ($fs.Calls -match 'dev test').Count -eq 2 -and
      $fs.Out -match 'SUITES msvc-minimal ran its first half only'
  } { $fs.Out }
  $re = Invoke-Gate 'batchRE' @{ test = $suiteGreen; 'build-waits' = @{} } @('-EarlySuites', '-Reach', 'a', '-Skip', $notEarned)
  Test-That 'under -Reach the switch changes nothing and says so: every build and the reach''s count come before any suite, and the verdict gains no field (T271, T400)' {
    $re.Code -eq 0 -and $re.Out -match '-EarlySuites changes nothing here: under -Reach' -and $re.Out -notmatch 'its own build is done' -and
      (Get-CallTime $re.Calls 'dev test -Preset') -gt (Get-CallTime $re.Calls 'build-end msvc-no-ecs 0$') -and
      (Get-CallTime $re.Calls 'dev test -Preset') -gt (Get-CallTime $re.Calls 'ctest --test-dir .*msvc-no-ecs' -Last) -and
      -not $re.Verdict.PSObject.Properties['memory_checks'] -and -not $re.Verdict.suites.'msvc-debug'.PSObject.Properties['started']
  } { $re.Out; $re.Calls }

  # ---- T292: -PipelineCache, off by default -------------------------------------------------------
  # Each stand-in suite says what it was given, one `test-cache <preset> <k-th run>` line a run, so a
  # case first holds that every run it speaks of is there: a run that never happened is no pass.
  $given = { param($calls) @($calls | Where-Object { $_ -match '^\S+ test-cache ' }) }
  $ran = { param($lines) @($lines | ForEach-Object { ($_ -split ' ')[2..3] -join ' ' } | Sort-Object) -join ',' }
  # The green batch's run, which names no switch: two suites with a second look, and the weaker card.
  Test-That 'without -PipelineCache no suite, second look or weaker card is given a run''s cache, and neither the console nor the verdict says a word of it (T292)' {
    $lines = & $given $g.Calls
    (& $ran $lines) -eq 'msvc-debug 0,msvc-debug 1,msvc-debug 2,msvc-minimal 0,msvc-no-ecs 0,msvc-no-ecs 1,msvc-release 0' -and
      @($lines | Where-Object { $_ -notmatch ' absent$' }).Count -eq 0 -and
      -not $g.Verdict.PSObject.Properties['pipeline_cache'] -and $g.Out -notmatch 'pipeline cache' -and
      @(Get-ChildItem -LiteralPath $g.Logs -Filter '*pipeline-cache*').Count -eq 0
  } { & $given $g.Calls }
  # With it: msvc-debug's part gives up in wave one and again as the weaker card, so both second looks
  # run. The suites leave two cache files, a part, and a part's temporary copy, which is no part.
  $bin = '10de-2b85-9b460000.bin'
  $partFile = "$bin.part-$('0a1' * 9)"   # 27 hexadecimal digits
  $pc = Invoke-Gate 'batchPC' @{
    test = @{
      'msvc-debug'   = @(@{ records = @('a:passed', 'water.1:gaveup'); cache = @{ "engine_water_tests/$bin" = 100 } }, @{ records = @('water.1:passed') },
                         @{ records = @('renderer.1:passed', 'water.1:gaveup') }, @{ records = @('water.1:passed') })
      'msvc-minimal' = $suiteGreen['msvc-minimal']
      'msvc-no-ecs'  = @(@{ records = @('c:passed'); cache = @{ "engine_water_tests/$partFile" = 40; "engine_water_tests/$partFile.77.3.tmp" = 7 } })
      'msvc-release' = @(@{ records = @('engine_view.1:passed'); cache = @{ "engine_view_tests/$bin" = 60 } })
    }
  } @('-PipelineCache', '-Skip', 'linux,budgets')
  $pcDir = Join-Path $pc.Logs 'batchPC-pipeline-cache'
  Test-That 'with -PipelineCache every suite of both waves, a part run again alone, the weaker card''s set and its own second look name one directory, beside the logs (T292)' {
    $lines = & $given $pc.Calls
    $pc.Code -eq 0 -and $pc.Verdict.green -and
      (& $ran $lines) -eq 'msvc-debug 0,msvc-debug 1,msvc-debug 2,msvc-debug 3,msvc-minimal 0,msvc-no-ecs 0,msvc-release 0' -and
      @($lines | Where-Object { -not $_.EndsWith(" in=$pcDir", [StringComparison]::OrdinalIgnoreCase) }).Count -eq 0 -and
      ($pc.Calls -match 'dev test -Preset msvc-debug .*device=titanxp').Count -eq 2 -and $pc.Out -match 'tagged rerun-water\.1\)' -and $pc.Out -match 'tagged weaker-card-rerun-water\.1\)'
  } { & $given $pc.Calls; $pc.Out }
  Test-That 'its verdict holds the directory, its bytes, its cache files and the parts left, no state and no red; and the gate leaves the directory where it is (T292)' {
    $c = $pc.Verdict.pipeline_cache
    $c.directory -eq $pcDir -and $c.bytes_at_start -eq 0 -and $c.bytes -eq 207 -and $c.files -eq 2 -and $c.part_files -eq 1 -and $c.not_read -eq '' -and
      -not $pc.Verdict.states.PSObject.Properties['pipeline_cache'] -and @($pc.Verdict.red).Count -eq 0 -and @($pc.Verdict.litter).Count -eq 0 -and
      $pc.Out -match '(?m)^PIPELINE CACHE 207 bytes, 2 cache files, 1 part files left \(at the start 0 bytes\)' -and
      @(Get-ChildItem -LiteralPath $pcDir -Recurse -File).Count -eq 4
  } { $pc.Verdict.pipeline_cache | ConvertTo-Json }
  # A second gate continues in the first one's directory, its suites started the other way there is
  # (-EarlySuites, each at its own build's end).
  $pd = Invoke-Gate 'batchPD' @{ test = $suiteGreen } @('-PipelineCache', '-PipelineCacheFrom', $pcDir, '-EarlySuites', '-SuiteSettleSeconds', '0', '-Skip', $notEarned)
  Test-That 'with -PipelineCacheFrom a later gate''s suites name the first gate''s directory, no other is made, and the verdict says what it held at the start (T292)' {
    $lines = & $given $pd.Calls
    $pd.Code -eq 0 -and (& $ran $lines) -eq 'msvc-debug 0,msvc-minimal 0,msvc-no-ecs 0,msvc-release 0' -and
      @($lines | Where-Object { -not $_.EndsWith(" in=$pcDir", [StringComparison]::OrdinalIgnoreCase) }).Count -eq 0 -and
      $pd.Verdict.pipeline_cache.directory -eq $pcDir -and $pd.Verdict.pipeline_cache.bytes_at_start -eq 207 -and $pd.Verdict.pipeline_cache.bytes -eq 207 -and
      @(Get-ChildItem -LiteralPath $pd.Logs -Filter '*pipeline-cache*').Count -eq 0
  } { & $given $pd.Calls; $pd.Out }
  # The steps that come after a suite has been started are where a variable left in the gate's own process
  # would show: the listener check behind both waves, and under -EarlySuites the builds beside a suite.
  Test-That 'no step but a suite holds the run''s cache, not even empty: neither the listener check after the waves nor a build made beside a suite (T292)' {
    ($pc.Calls -match 'check-no-listeners -Preset msvc-release').Count -eq 1 -and ($pd.Calls -match 'dev build -Preset msvc-no-ecs').Count -eq 1 -and
      @(@($pc.Calls) + @($pd.Calls) | Where-Object { $_ -match ' cache-leaked ' }).Count -eq 0
  } { @($pc.Calls) + @($pd.Calls) | Where-Object { $_ -match ' cache-leaked |check-no-listeners|dev build' } }
  Test-That 'a -PipelineCacheFrom inside the gate worktree is refused, and nothing is made (T292)' {
    $o = Invoke-GateRaw 'batchPX' (Join-Path $base 'logs-batchPX') @('-PipelineCache', '-PipelineCacheFrom', (Join-Path $repo 'tools'))
    $o.Code -eq 2 -and $o.Out -match 'inside the gate worktree' -and -not (Test-Path -LiteralPath (Join-Path $base 'logs-batchPX'))
  }

  # ---- what only green suites earn, red when it fails ---------------------------------------------
  $after = @{
    test = @{
      'msvc-debug'   = @(@{ records = @('a:passed') }, @{ records = @('renderer.1:failed', 'water:passed') })
      'msvc-minimal' = $suiteGreen['msvc-minimal']; 'msvc-no-ecs' = $suiteGreen['msvc-no-ecs']; 'msvc-release' = $suiteGreen['msvc-release']
    }
    listeners = 1; budgets = 3
  }
  $w = Invoke-Gate 'batchG' $after @('-Skip', 'linux')
  Test-That 'a listener check, budgets or weaker card that fails is red by name, and the suites stay green' {
    $w.Code -eq 1 -and ($w.Verdict.red -contains 'listeners') -and ($w.Verdict.red -contains 'budgets') -and ($w.Verdict.red -contains 'weaker card msvc-debug') -and
      -not $w.Verdict.weaker_card.ok -and $w.Verdict.suites.'msvc-debug'.ok -and $w.Out -match 'SUITE msvc-debug FAILED \(failed: renderer\.1\)'
  }

  # ---- T291: a part that gives up in wave one and again as the weaker card ------------------------
  # Each second look's console says which run it was, so a console written over by the other is seen.
  # Before T291 both were tagged `rerun-renderer.2`: the weaker card's console replaced wave one's, no
  # `weaker-card-rerun-` file existed, and the verdict held no record naming either look's logs.
  $twice = @{
    test = @{
      'msvc-debug'   = @(@{ records = @('a:passed', 'renderer.2:gaveup') }, @{ records = @('renderer.2:passed'); stdout = 'wave one second look' },
                         @{ records = @('renderer.1:passed', 'renderer.2:gaveup') }, @{ records = @('renderer.2:passed'); stdout = 'weaker card second look' })
      'msvc-minimal' = $suiteGreen['msvc-minimal']; 'msvc-no-ecs' = $suiteGreen['msvc-no-ecs']; 'msvc-release' = $suiteGreen['msvc-release']
    }
  }
  $tw = Invoke-Gate 'batchT' $twice @('-Skip', 'linux')
  $twOne = @($tw.Verdict.suites.'msvc-debug'.rerun_logs)
  $twWeak = @($tw.Verdict.weaker_card.rerun_logs)
  $twConsoleOne = Join-Path $tw.Logs 'batchT-msvc-debug-rerun-renderer.2.log'
  $twConsoleWeak = Join-Path $tw.Logs 'batchT-msvc-debug-weaker-card-rerun-renderer.2.log'
  Test-That 'a part that gives up in wave one and again as the weaker card keeps two consoles and two kept logs, each its own run''s (T291)' {
    $one = if (Test-Path -LiteralPath $twConsoleOne) { Get-Content -LiteralPath $twConsoleOne -Raw } else { '' }
    $weak = if (Test-Path -LiteralPath $twConsoleWeak) { Get-Content -LiteralPath $twConsoleWeak -Raw } else { '' }
    $tw.Code -eq 0 -and $tw.Verdict.green -and $tw.Verdict.integrity.faults -eq 0 -and
      $one -match 'wave one second look' -and $one -notmatch 'weaker card' -and $weak -match 'weaker card second look' -and
      @(Get-ChildItem -LiteralPath $tw.Logs -Filter 'batchT-msvc-debug-rerun-renderer.2-LastTest-*.log').Count -eq 1 -and
      @(Get-ChildItem -LiteralPath $tw.Logs -Filter 'batchT-msvc-debug-weaker-card-rerun-renderer.2-LastTest-*.log').Count -eq 1 -and
      $tw.Out -match 'RERUN msvc-debug renderer\.2: passed \(exit 0; tagged rerun-renderer\.2\)' -and
      $tw.Out -match 'RERUN msvc-debug renderer\.2: passed \(exit 0; tagged weaker-card-rerun-renderer\.2\)'
  } { $tw.Out }
  Test-That 'the verdict names each second look by its own console, holds and kept log, wave one''s under the suite and the weaker card''s under weaker_card (T291)' {
    $twOne.Count -eq 1 -and $twWeak.Count -eq 1 -and
      $twOne[0].test -eq 'renderer.2' -and $twOne[0].status -eq 'passed' -and $twOne[0].tag -eq 'rerun-renderer.2' -and
      (Split-Path -Leaf $twOne[0].console) -eq 'batchT-msvc-debug-rerun-renderer.2.log' -and
      (Split-Path -Leaf $twOne[0].holds) -eq 'batchT-msvc-debug-rerun-renderer.2-holds.jsonl' -and
      @($twOne[0].logs).Count -eq 1 -and (Split-Path -Leaf @($twOne[0].logs)[0]) -like 'batchT-msvc-debug-rerun-renderer.2-LastTest-*.log' -and
      $twWeak[0].test -eq 'renderer.2' -and $twWeak[0].status -eq 'passed' -and $twWeak[0].tag -eq 'weaker-card-rerun-renderer.2' -and
      (Split-Path -Leaf $twWeak[0].console) -eq 'batchT-msvc-debug-weaker-card-rerun-renderer.2.log' -and
      (Split-Path -Leaf $twWeak[0].holds) -eq 'batchT-msvc-debug-weaker-card-rerun-renderer.2-holds.jsonl' -and
      @($twWeak[0].logs).Count -eq 1 -and (Split-Path -Leaf @($twWeak[0].logs)[0]) -like 'batchT-msvc-debug-weaker-card-rerun-renderer.2-LastTest-*.log' -and
      $tw.Verdict.suites.'msvc-debug'.reruns -contains 'renderer.2: passed' -and $tw.Verdict.weaker_card.reruns -contains 'renderer.2: passed'
  } { $tw.Verdict | ConvertTo-Json -Depth 6 }

  # ---- T220: the budgets inconclusive, flown again alone, and a follow-up that completes them -----
  $busyGreen = @{ test = @{
      'msvc-debug' = @(@{ records = @('a:passed') }, @{ records = @('renderer.1:passed', 'water:passed') })
      'msvc-minimal' = $suiteGreen['msvc-minimal']; 'msvc-no-ecs' = $suiteGreen['msvc-no-ecs']; 'msvc-release' = $suiteGreen['msvc-release'] } }
  $h = Invoke-Gate 'batchH' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r2') }, @{ exit = 4; busy = @('r2') }) }) @('-Skip', 'linux', '-BudgetWaitQuiet', '300')
  Test-That 'budgets over only on a busy machine: the busy run is flown once more by itself, and busy again is inconclusive, neither red nor green (exit 4)' {
    $h.Code -eq 4 -and -not $h.Verdict.green -and @($h.Verdict.red).Count -eq 0 -and ($h.Verdict.inconclusive -join ',') -eq 'budgets' -and
      $h.Verdict.states.budgets -eq 'inconclusive' -and $h.Verdict.states.listeners -eq 'green' -and $h.Verdict.states.linux -eq 'skipped' -and
      ($h.Calls -match 'frame-budget -Preset msvc-release -WaitQuiet 300 -Out').Count -eq 1 -and
      ($h.Calls -match 'frame-budget -Preset msvc-release -Run r2 -WaitQuiet 300 -Out').Count -eq 1 -and @($h.Verdict.budgets.flights).Count -eq 2 -and
      $h.Out -match 'GATE batchH exit 4'
  }
  Test-That 'after-gate refuses an inconclusive verdict and names what is open' {
    $o = (Invoke-TestScript $afterScript -Gate $repo -Main $repo -Verdict (Join-Path $h.Logs 'batchH-gate.verdict.json') -CopyTo (Join-Path $base 'h-copy')).Out
    $LASTEXITCODE -eq 2 -and $o -match 'inconclusive: budgets'
  }
  $hVerdict = Join-Path $h.Logs 'batchH-gate.verdict.json'
  $i = Invoke-Gate 'batchI' @{ budgets = 0 } @('-Skip', 'linux', '-Completes', $hVerdict)
  Test-That 'a follow-up completes the verdict: only the budgets fly, and the folded verdict is green with each step''s source' {
    $i.Code -eq 0 -and $i.Verdict.green -and $i.Verdict.tip -eq $h.Verdict.tip -and $i.Verdict.completes -eq $hVerdict -and
      ($i.Calls -match 'frame-budget').Count -eq 1 -and ($i.Calls -match 'dev (docs|lint|test)|check-no-listeners|linux-build').Count -eq 0 -and
      ($i.Calls -match 'dev build -Preset msvc-release \| ').Count -eq 1 -and @($i.Calls -match 'dev build -Preset (?!msvc-release)').Count -eq 0 -and
      (Get-CallTime $i.Calls 'dev build -Preset msvc-release') -lt (Get-CallTime $i.Calls 'frame-budget') -and $i.Verdict.states.builds -eq 'green' -and
      (@($i.Verdict.sources.builds | ForEach-Object { $_.batch }) -join '+') -eq 'batchH+batchI' -and $i.Verdict.sources.linux[0].batch -eq 'batchI' -and
      $i.Verdict.sources.budgets[0].batch -eq 'batchI' -and $i.Verdict.sources.suites[0].batch -eq 'batchH' -and $i.Verdict.sources.listeners[0].batch -eq 'batchH' -and
      $i.Verdict.sources.suites[0].ended -eq $h.Verdict.ended -and $i.Verdict.states.linux -eq 'skipped' -and
      (@($i.Verdict.sources.tree | ForEach-Object { $_.batch }) -join '+') -eq 'batchH+batchI' -and $i.Verdict.suites.'msvc-debug'.ok
  }
  Test-That 'after-gate reads the folded verdict like any other, and says where each step came from' {
    Write-Text (Join-Path $repo 'build/msvc-release/bin/engine-view.exe') 'bytes'
    $mainI = Join-Path $base 'main-i'
    & git clone -q $repo $mainI 2>$null
    $o = (Invoke-TestScript $afterScript -Gate $repo -Main $mainI -Verdict (Join-Path $i.Logs 'batchI-gate.verdict.json') -CopyTo (Join-Path $base 'i-copy') -Install (Join-Path $base 'i-install') -Sdk (Join-Path $base 'i-sdk')).Out
    $LASTEXITCODE -eq 0 -and $o -match 'batchI completes .*budgets from batchI' -and $o -match 'MAIN already holds' -and (Test-Path -LiteralPath (Join-Path $base 'i-install/engine-view.exe'))
  }
  $j = Invoke-Gate 'batchJ' ($busyGreen + @{ budgets = @(@{ exit = 1 }) }) @('-Skip', 'linux')
  Test-That 'a budget over on a quiet machine is red, is not flown again, and no follow-up completes it' {
    $again = Invoke-GateRaw 'batchJ2' (Join-Path $base 'logs-batchJ2') @('-Completes', (Join-Path $j.Logs 'batchJ-gate.verdict.json'))
    $j.Code -eq 1 -and ($j.Verdict.red -contains 'budgets') -and $j.Verdict.states.budgets -eq 'red' -and ($j.Calls -match 'frame-budget').Count -eq 1 -and
      $again.Code -eq 2 -and $again.Out -match 'budgets red: a red step is a verdict'
  }
  # The same run carries two of the occupancy step's ways out (T260's read): a table the console lines
  # cannot print, and raw capture files an earlier, stopped run left in another *-occupancy folder of
  # the same -Logs, which the gate sweeps before anything else.
  $kLeft = Join-Path $base 'logs-batchK/batchStopped-occupancy/o1'
  New-Item -ItemType Directory -Force -Path $kLeft | Out-Null
  Set-Content -LiteralPath (Join-Path $kLeft 'profile.nsys-rep') 'raw report' -NoNewline; Set-Content -LiteralPath (Join-Path $kLeft 'read.txt') 'kept' -NoNewline
  $k = Invoke-Gate 'batchK' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r1') }, @{ exit = 0 }); 'occupancy-malformed' = $true }) @('-Skip', 'linux')
  Test-That 'a busy over that is within budget when flown again by itself is green, both flights in the verdict' {
    $k.Code -eq 0 -and $k.Verdict.green -and $k.Verdict.states.budgets -eq 'green' -and ($k.Calls -match 'frame-budget -Preset msvc-release -Run r1 ').Count -eq 1 -and
      (@($k.Verdict.budgets.flights | ForEach-Object { $_.exit }) -join ',') -eq '4,0'
  }
  Test-That 'an occupancy step that throws in the gate is its column''s failed, and the gate goes on green (T260''s read)' {
    $k.Code -eq 0 -and $k.Verdict.occupancy.recorded -eq 'failed' -and $k.Verdict.occupancy.why -match '^the step threw: .*zones' -and
      $k.Out -match 'OCCUPANCY failed \(recorded, decides nothing\)' -and -not $k.Verdict.states.PSObject.Properties['occupancy']
  }
  Test-That 'raw capture files a stopped run left in the -Logs are deleted at the gate''s start and named; the kept files stay (T260''s read)' {
    $sw = @($k.Verdict.occupancy_raw_swept_at_start)
    $sw.Count -eq 1 -and ($sw[0].name -replace '\\', '/') -eq 'batchStopped-occupancy/o1/profile.nsys-rep' -and $sw[0].bytes -eq 10 -and $sw[0].deleted -and
      -not (Test-Path -LiteralPath (Join-Path $kLeft 'profile.nsys-rep')) -and (Test-Path -LiteralPath (Join-Path $kLeft 'read.txt')) -and
      $k.Out -match 'OCCUPANCY raw file an earlier run left: batchStopped-occupancy.o1.profile\.nsys-rep \(10 bytes\), deleted'
  }
  # T262: the limit per pass. A pass past its limit on a quiet machine is the gate's red, named; beside
  # a busy machine it is the column's inconclusive and holds nothing.
  $kr = Invoke-Gate 'batchKR' ($busyGreen + @{ budgets = 0; 'occupancy-state' = 'red' }) @('-Skip', 'linux')
  Test-That 'a pass past its limit on a quiet machine: the gate is red by occupancy, the line says what was over (T262)' {
    $kr.Code -eq 1 -and ($kr.Verdict.red -contains 'occupancy') -and $kr.Verdict.occupancy.state -eq 'red' -and
      $kr.Out -match 'OCCUPANCY o1: recorded: 3 frames of 10\.00 ms, tie checked; resolve 5\.00 ms \(15% issue / 20% warps\); limits RED: resolve 5\.000 ms over its 4\.000' -and $kr.Out -match 'OCCUPANCY RED'
  }
  $ki = Invoke-Gate 'batchKI' ($busyGreen + @{ budgets = 0; 'occupancy-state' = 'inconclusive' }) @('-Skip', 'linux')
  Test-That 'the same beside a busy machine: the column inconclusive, the gate green, no state among states (T262)' {
    $ki.Code -eq 0 -and $ki.Verdict.green -and $ki.Verdict.occupancy.state -eq 'inconclusive' -and -not $ki.Verdict.states.PSObject.Properties['occupancy'] -and
      $ki.Out -match 'limits inconclusive: resolve 5\.000 ms over its 4\.000' -and $ki.Out -match 'inconclusive, holds nothing'
  }
  # T253: the end flight as a pair, against a kept binary whose own budgets rested on one pair.
  $keptPrev = Join-Path $base 'kept-previous'
  Write-Text (Join-Path $keptPrev 'engine-view.exe') 'the previous gate''s bytes'
  Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
  Write-Text (Join-Path $keptPrev 'kept.json') ((New-KeptRecord -Exe (Join-Path $keptPrev 'engine-view.exe') -Commit 'prev0123456789' -Batch 'bPrev' `
    -Budgets ([pscustomobject]@{ state = 'green'; rests_on = @('front', 'end', 'pair'); pair_chains = [pscustomobject]@{ r1 = 1 } })) | ConvertTo-Json -Depth 5)
  $kp = Invoke-Gate 'batchKP' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r1') }, @{ exit = 0; paired = @('r1') }) }) @('-Skip', 'linux', '-BudgetPrevious', $keptPrev)
  Test-That 'with -BudgetPrevious the busy run''s end flight is a pair against the kept binary, and a run it completes is green, the chain one longer (T253)' {
    $kp.Code -eq 0 -and $kp.Verdict.states.budgets -eq 'green' -and ($kp.Calls -match 'frame-budget -Preset msvc-release -Run r1 .*-Previous ').Count -eq 1 -and
      ($kp.Calls -match 'frame-budget -Preset msvc-release -WaitQuiet .*-Previous').Count -eq 0 -and
      ($kp.Verdict.budgets.rests_on -join ',') -eq 'front,end,pair' -and $kp.Verdict.budgets.pair_chains.r1 -eq 2 -and @($kp.Verdict.budgets.pair_chains.PSObject.Properties).Count -eq 1 -and ($kp.Verdict.budgets.paired_runs -join ',') -eq 'r1' -and
      $kp.Verdict.budgets.paired_against.batch -eq 'bPrev' -and $kp.Out -match 'BUDGETS paired against the gated binary of prev01234567 \(bPrev\)'
  }
  $keptBare = Join-Path $base 'kept-bare'
  Write-Text (Join-Path $keptBare 'engine-view.exe') 'bytes nobody recorded'
  $kq = Invoke-Gate 'batchKQ' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r1') }, @{ exit = 0 }) }) @('-Skip', 'linux', '-BudgetPrevious', $keptBare)
  # No budget flight names the folder; the occupancy step is handed it and reads the kept binary itself,
  # flying nothing beside a folder with no kept.json (T327; gpu-pass-metrics.Tests holds that refusal).
  Test-That 'a -BudgetPrevious that is no kept binary flies the end flight alone, as before, and says why (T253)' {
    $kq.Code -eq 0 -and $kq.Verdict.states.budgets -eq 'green' -and ($kq.Calls -match 'frame-budget .*-Previous').Count -eq 0 -and
      ($kq.Calls -match 'gpu-pass-metrics gate .*-Previous ').Count -eq 1 -and $kq.Out -match 'BUDGETS not paired: no kept\.json' -and
      ($kq.Verdict.budgets.rests_on -join ',') -eq 'front,end' -and -not $kq.Verdict.budgets.PSObject.Properties['pair_chains'] -and -not $kq.Verdict.budgets.PSObject.Properties['red_by_pair']
  }
  $ks = Invoke-Gate 'batchKS' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r1') }, @{ exit = 1; pairover = @('r1') }) }) @('-Skip', 'linux', '-BudgetPrevious', $keptPrev)
  Test-That 'a pair''s red is red, and its verdict keeps it carryable, keyed by the kept binary it was flown against (T253)' {
    $ks.Code -eq 1 -and $ks.Verdict.states.budgets -eq 'red' -and -not (@($ks.Verdict.budgets.inputs.why) -match 'pair|did not measure') -and
      (@($ks.Verdict.budgets.red_by_pair.runs) -join ',') -eq 'r1' -and $ks.Verdict.budgets.red_by_pair.engine_view_sha256 -eq (Read-KeptBinary -Dir $keptPrev).Sha256 -and
      -not $ks.Verdict.budgets.PSObject.Properties['pair_chains']
  }
  $kl = Invoke-Gate 'batchKL' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r1') }, @{ exit = 0 }); 'linux-hold' = @{ 'linux-clang-minimal' = 4000 } })
  Test-That 'the end flight waits for the Linux leg: no container of the gate''s runs beside it (T252, S1)' {
    $end = Get-CallTime $kl.Calls 'frame-budget -Preset msvc-release -Run r1 '
    $kl.Code -eq 0 -and $kl.Verdict.states.budgets -eq 'green' -and $kl.Verdict.states.linux -eq 'green' -and
      $end -gt (Get-CallTime $kl.Calls 'linux-build-end linux-clang-minimal') -and $kl.Out -match 'waiting for the linux leg'
  }
  Test-That 'a follow-up is refused for a verdict of another commit or of a tree that changed while it ran' {
    $hv = Get-Content -LiteralPath $hVerdict -Raw | ConvertFrom-Json
    $other = Join-Path $base 'other-tip.json'; $hv.tip = '0000000000000000000000000000000000000000'; Write-Text $other ($hv | ConvertTo-Json -Depth 8)
    $hv = Get-Content -LiteralPath $hVerdict -Raw | ConvertFrom-Json
    $dirt = Join-Path $base 'dirty-run.json'; $hv.tree_changed = @('README.md'); Write-Text $dirt ($hv | ConvertTo-Json -Depth 8)
    $a = Invoke-GateRaw 'batchL' (Join-Path $base 'logs-batchL') @('-Completes', $other)
    $b2 = Invoke-GateRaw 'batchL' (Join-Path $base 'logs-batchL') @('-Completes', $dirt)
    $a.Code -eq 2 -and $a.Out -match 'nothing folds across two HEADs' -and $b2.Code -eq 2 -and $b2.Out -match 'nothing folds across a dirty tree'
  }
  $i2 = Invoke-Gate 'batchI2' @{ budgets = 0; 'build-fails' = @{ 'msvc-release' = 3 } } @('-Skip', 'linux', '-Completes', $hVerdict)
  Test-That 'a follow-up whose release build fails is red, and flies nothing over what the build left (T220-L4)' {
    $i2.Code -eq 1 -and ($i2.Verdict.red -contains 'build msvc-release') -and $i2.Verdict.states.builds -eq 'red' -and
      $i2.Verdict.states.budgets -eq 'not run' -and ($i2.Calls -match 'frame-budget|check-no-listeners').Count -eq 0 -and
      ($i2.Calls -match 'dev build -Preset msvc-release').Count -eq 3 -and -not $i2.Verdict.steps.follow_up_build.ok
  }
  $m = Invoke-Gate 'batchM' @{ budgets = 1 } @('-Skip', 'linux', '-Completes', $hVerdict)
  Test-That 'a follow-up whose own budgets come back over on a quiet machine is red (exit 1), and after-gate refuses it (T220-L6)' {
    $o = (Invoke-TestScript $afterScript -Gate $repo -Main $repo -Verdict (Join-Path $m.Logs 'batchM-gate.verdict.json') -CopyTo (Join-Path $base 'm-copy')).Out
    $LASTEXITCODE -eq 2 -and $o -match 'not green \(red: budgets; steps red: budgets' -and -not (Test-Path -LiteralPath (Join-Path $base 'm-copy')) -and
      $m.Code -eq 1 -and -not $m.Verdict.green -and ($m.Verdict.red -contains 'budgets') -and $m.Verdict.states.budgets -eq 'red' -and
      $m.Verdict.sources.budgets[0].batch -eq 'batchM' -and ($m.Calls -match 'frame-budget').Count -eq 1
  }
  $n = Invoke-Gate 'batchN' @{} @('-Skip', 'budgets', '-Completes', $hVerdict)
  Test-That 'a follow-up that -Skips an inconclusive step keeps it inconclusive, never promoted, and says so in its exit 4 (T220-L1)' {
    $n.Code -eq 4 -and -not $n.Verdict.green -and $n.Verdict.states.budgets -eq 'inconclusive' -and $n.Verdict.sources.budgets[0].batch -eq 'batchH' -and
      $n.Verdict.states.linux -eq 'green' -and $n.Verdict.sources.linux[0].batch -eq 'batchN' -and ($n.Calls -match 'frame-budget|dev ').Count -eq 0 -and
      $n.Out -match 'GATE batchN exit 4 .*not green: inconclusive: budgets'
  }
  $hv = Get-Content -LiteralPath $hVerdict -Raw | ConvertFrom-Json
  $hv.states.PSObject.Properties.Remove('weaker-card')
  $missing = Join-Path $base 'missing-step.json'; Write-Text $missing ($hv | ConvertTo-Json -Depth 8)
  $o2 = Invoke-Gate 'batchO' @{ budgets = 0 } @('-Skip', 'linux,weaker-card', '-Completes', $missing)
  Test-That 'a step the earlier verdict lacks and the follow-up -Skips is recorded skipped, as a plain gate records it (T220-L1)' {
    $o2.Code -eq 0 -and $o2.Verdict.green -and $o2.Verdict.states.'weaker-card' -eq 'skipped' -and $o2.Verdict.sources.'weaker-card'[0].batch -eq 'batchO' -and
      $o2.Verdict.states.budgets -eq 'green' -and ($o2.Calls -match 'device=titanxp').Count -eq 0
  }
  $rv = Invoke-Gate 'batchR' $busyGreen @('-Reach', 'a', '-Skip', 'linux,listeners,budgets,weaker-card')
  $r2 = Invoke-Gate 'batchR2' @{ budgets = 0 } @('-Skip', 'linux,listeners,weaker-card', '-Completes', (Join-Path $rv.Logs 'batchR-gate.verdict.json'))
  Test-That 'a fold of a -Reach verdict records that reach, and says so as it starts (T220-M1)' {
    $rv.Code -eq 0 -and $rv.Verdict.reach -eq 'a' -and $r2.Code -eq 0 -and $r2.Verdict.reach -eq 'a' -and
      $r2.Out -match "its suites under -Reach 'a'" -and $r2.Verdict.states.listeners -eq 'skipped' -and $r2.Verdict.sources.listeners[0].batch -eq 'batchR2'
  }
  Test-That 'a -Completes naming the verdict this run would write is refused before anything is set aside (T220-L5)' {
    $self = Invoke-GateRaw 'batchH' $h.Logs @('-Completes', $hVerdict)
    $self.Code -eq 2 -and $self.Out -match 'names the verdict this run would write' -and $self.Out -match 'a -Batch of its own \(not batchH\)' -and
      (Test-Path -LiteralPath $hVerdict) -and @(Get-ChildItem -LiteralPath $h.Logs -Filter 'batchH-gate.verdict.previous-*').Count -eq 0
  }

  # ---- a follow-up, and a leg that leaves no verdict ---------------------------------------------
  $follow = @{
    test = @{
      'msvc-debug'   = @(@{ nolog = $true; exit = 0; stdout = '100% tests passed, 0 tests failed out of 4' })
      'msvc-minimal' = @(@{ records = @('world:passed') })
      'msvc-no-ecs'  = @(@{ records = @('world:passed') })
      'msvc-release' = @(@{ records = @('engine_view.1:passed') })
    }
    ctest = @{ 'msvc-debug' = @('world', 'docs_check', 'tools.lint', 'tools.gate_scenarios', 'tools.game_sdk_refusals', 'tools.game_sdk@gpu'); 'msvc-minimal' = @('world', 'docs_check'); 'msvc-no-ecs' = @('world', 'docs_check') }
  }
  $f = Invoke-Gate 'batchC' $follow @('-Reach', 'world|docs_check', '-Skip', 'linux,listeners,budgets,weaker-card')
  Test-That 'a follow-up runs wave one with its reach anchored, and nothing it skipped' {
    ($f.Calls -match [regex]::Escape('dev test -Preset msvc-no-ecs -Filter ^(world|docs_check|lint\.banned_patterns|')).Count -eq 1 -and
      ($f.Calls -match 'dev test -Preset msvc-no-ecs -Filter \S*structure_check\S* -Jobs 3 -SkipInvariantGpu').Count -eq 1 -and
      ($f.Calls -match 'linux-build|check-no-listeners|frame-budget|remote-build').Count -eq 0
  }
  Test-That 'beside the reach, every wave-one suite runs the checks every change can fail, and msvc-debug the tools'' tests that need no driver but the scenarios and the exporter''s refusals (T235, T489)' {
    $d = @($f.Calls -match 'dev test -Preset msvc-debug -Filter ')
    $d.Count -eq 1 -and $d[0] -match 'tools\\\.lint' -and $d[0] -notmatch 'gate_scenarios|game_sdk' -and $d[0] -match 'build\\\.shader_pool' -and
      ($f.Calls -match 'dev test -Preset msvc-minimal -Filter \S*tools').Count -eq 0 -and
      (@($f.Verdict.reach_added.'msvc-debug') -contains 'tools.lint') -and (@($f.Verdict.reach_added.'msvc-minimal') -contains 'structure_check') -and
      $f.Out -match 'REACH adds in msvc-debug: \d+ tests that need no driver'
  }
  Test-That 'a suite that kept no CTest log has no verdict, and the summary fails for it whatever its console said' {
    $f.Code -eq 1 -and ($f.Verdict.no_verdict -contains 'suite msvc-debug') -and ($f.Verdict.red -contains 'no verdict: suite msvc-debug')
  }
  # T271: a reach with an alternative that selects no test in any wave-one build (gate b82b's water\.\d
  # was one; a renamed test or a typing error is another) is red by its name, and no suite runs.
  $s = Invoke-Gate 'batchS' $busyGreen @('-Reach', 'a|nosuch', '-Skip', 'linux,listeners,budgets,weaker-card')
  Test-That 'a reach alternative that selects no test in any wave-one build is red by its name before a suite runs (T271)' {
    $s.Code -eq 1 -and ($s.Verdict.red -contains "reach selects nothing: 'nosuch'") -and ($s.Calls -match 'dev test').Count -eq 0 -and
      $s.Verdict.states.suites -eq 'not run' -and $s.Verdict.reach_counts.nosuch.'msvc-no-ecs' -eq 0 -and $s.Verdict.reach_counts.a.'msvc-debug' -eq 1 -and
      $s.Out -match "REACH 'nosuch' selects 0 in msvc-debug, 0 in msvc-minimal, 0 in msvc-no-ecs" -and $s.Out -match 'SUITES not run: an alternative of the reach' -and
      ($s.Calls -match 'ctest --test-dir .*msvc-minimal -N -R \^\(nosuch\)\$').Count -eq 1
  }
  Test-That 'a follow-up''s verdict records the tests each suite ran beside its filter, and after-gate says them and the reach''s counts as it starts (T271)' {
    $o = (Invoke-TestScript $afterScript -Gate $repo -Main $repo -Verdict (Join-Path $s.Logs 'batchS-gate.verdict.json') -CopyTo (Join-Path $base 's-copy')).Out
    $rS = Get-Content -LiteralPath (Join-Path $base 'logs-batchR/batchR-gate.verdict.json') -Raw | ConvertFrom-Json
    $LASTEXITCODE -eq 2 -and $o -match "batchS is a follow-up under -Reach 'a\|nosuch'; tests its suites ran: msvc-debug no suite" -and
      $o -match "'nosuch' selected 0 in msvc-debug, 0 in msvc-minimal, 0 in msvc-no-ecs" -and
      $rS.suites.'msvc-debug'.tests -eq 1 -and $rS.suites.'msvc-release'.tests -eq 1 -and $rS.suites.'msvc-debug'.filter -match '^\^\(a'
  }

  # ---- a failed check, a stray file at the root (Sunday's `$null`), a tracked file changed --------
  $d = Invoke-Gate 'batchD' @{ lint = 1; 'docs-writes' = @('$null', 'README.md'); test = @{} } @('-Skip', 'linux')
  Test-That 'a failed lint runs no suite and fails the gate' { $d.Code -eq 1 -and $d.Out -match 'LINT exit 1' -and $d.Out -match 'SUITES not run' -and ($d.Calls -match 'dev test').Count -eq 0 }
  Test-That 'a file a step left at the gate worktree''s root is named and fails the gate' { ($d.Verdict.litter -contains '$null') -and ($d.Verdict.red -contains 'litter') }
  Test-That 'a tracked file a step changed during the gate is named and fails the gate' {
    ($d.Verdict.red -contains 'tree changed') -and (@($d.Verdict.tree_changed) -match 'README\.md').Count -eq 1 -and $d.Out -match 'TREE CHANGED during the gate'
  }
  Remove-Item -LiteralPath (Join-Path $repo '$null') -Force -ErrorAction SilentlyContinue
  Invoke-TGit $repo @('checkout', '--', 'README.md') | Out-Null

  # ---- refusals: a log directory inside the worktree, a worktree that is not its HEAD -------------
  Test-That 'the gate refuses a log directory inside the gate worktree, and makes nothing there' {
    $o = Invoke-GateRaw 'x' (Join-Path $repo 'logs')
    $o.Code -eq 2 -and $o.Out -match 'inside the gate worktree' -and -not (Test-Path -LiteralPath (Join-Path $repo 'logs'))
  }
  $dirtyLogs = Join-Path $base 'logs-dirty'
  Write-Text (Join-Path $dirtyLogs 'dirty-gate.verdict.json') (@{ batch = 'dirty'; tip = 'x'; green = $true; red = @() } | ConvertTo-Json)
  Write-Text (Join-Path $repo 'README.md') 'changed by hand'
  $t = Invoke-GateRaw 'dirty' $dirtyLogs
  Invoke-TGit $repo @('checkout', '--', 'README.md') | Out-Null
  Test-That 'the gate refuses a worktree with a tracked change, and the last green verdict of the batch is set aside first' {
    $t.Code -eq 2 -and $t.Out -match 'not clean at its HEAD' -and $t.Out -match 'README\.md' -and
      -not (Test-Path -LiteralPath (Join-Path $dirtyLogs 'dirty-gate.verdict.json')) -and @(Get-ChildItem -LiteralPath $dirtyLogs -Filter 'dirty-gate.verdict.previous-*.json').Count -eq 1
  }
  Write-Text (Join-Path $repo 'stray.txt') 'left by someone'
  $u = Invoke-GateRaw 'dirty' $dirtyLogs
  Remove-Item -LiteralPath (Join-Path $repo 'stray.txt') -Force
  Test-That 'the gate refuses a worktree with an untracked file git does not ignore' { $u.Code -eq 2 -and $u.Out -match 'stray\.txt' }
  $mergeHead = Join-Path $repo (Invoke-TGit $repo @('rev-parse', '--git-path', 'MERGE_HEAD'))
  Write-Text $mergeHead (Invoke-TGit $repo @('rev-parse', 'HEAD'))
  $mh = Invoke-GateRaw 'dirty' $dirtyLogs
  Remove-Item -LiteralPath $mergeHead -Force
  Test-That 'the gate refuses a worktree with an unfinished merge' { $mh.Code -eq 2 -and $mh.Out -match 'MERGE_HEAD exists' }

  # ---- T252: the budgets first, and carried by their bytes -----------------------------------------
  # A stand-in tree of its own, with a budget file, a scene that names a glTF that names a buffer, and
  # a release engine-view (git-ignored, as build/ is), so a verdict records bytes it can carry by.
  $mainRepo = $repo
  $repo = Join-Path $base 'repo-carry'
  New-GateRepo $repo
  Write-Text (Join-Path $repo 'content/budgets/frame-budgets.json') '{"runs":[{"id":"r1","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json"},{"id":"r2","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json"}]}'
  Write-Text (Join-Path $repo 'content/test-scenes/s/scene.json') '{"meshes":[{"file":"m.gltf"}]}'
  Write-Text (Join-Path $repo 'content/test-scenes/s/path.json') '{"keys":[]}'
  Write-Text (Join-Path $repo 'content/test-scenes/s/m.gltf') '{"buffers":[{"uri":"m.bin"}]}'
  Write-Text (Join-Path $repo 'content/test-scenes/s/m.bin') 'mesh bytes'
  Invoke-TGit $repo @('add', '.') | Out-Null
  Invoke-TGit $repo @('commit', '-q', '-m', 'a budget file and its scene') | Out-Null
  $view = Join-Path $repo ('build/msvc-release/bin/engine-view' + $(if ($IsWindows) { '.exe' } else { '' }))
  Write-Text $view 'the release engine-view, first build'
  $t1 = Invoke-Gate 'batchT1' ($busyGreen + @{ budgets = 1 }) @('-Skip', 'linux') 'carry'
  Test-That 'a budget over at the front is red, and the gate goes on: the suites, the listener check and the weaker card all run, and the verdict is red as before (T252)' {
    $t1.Code -eq 1 -and $t1.Verdict.states.budgets -eq 'red' -and ($t1.Verdict.red -contains 'budgets') -and $t1.Out -match 'BUDGETS RED at the front: the gate goes on' -and
      $t1.Verdict.states.suites -eq 'green' -and $t1.Verdict.states.listeners -eq 'green' -and $t1.Verdict.states.'weaker-card' -eq 'green' -and
      (Get-CallTime $t1.Calls 'frame-budget') -lt (Get-CallTime $t1.Calls 'dev test') -and $t1.Verdict.budgets.inputs.carryable -and
      $t1.Verdict.budgets.inputs.files.'content/test-scenes/s/m.bin' -match '^[0-9a-f]{64}$'
  }
  # A follow-up on the same bytes, in the same -Logs: carried, red, from batchT1, nothing flown.
  $t2 = Invoke-Gate 'batchT2' ($busyGreen + @{ budgets = 0 }) @('-Skip', 'linux') 'carry'
  Test-That 'a follow-up whose release engine-view and inputs are the same bytes carries the step, flies nothing, and names the verdict it carried from (T252)' {
    $t2.Code -eq 1 -and ($t2.Calls -match 'frame-budget').Count -eq 0 -and $t2.Verdict.states.budgets -eq 'red' -and
      $t2.Verdict.budgets.carried_from -eq (Join-Path $t2.Logs 'batchT1-gate.verdict.json') -and $t2.Verdict.sources.budgets[0].batch -eq 'batchT1' -and
      $t2.Out -match 'BUDGETS CARRIED from .*batchT1-gate\.verdict\.json \(batchT1\): red' -and $t2.Verdict.budgets.inputs.digest -eq $t1.Verdict.budgets.inputs.digest
  }
  Write-Text $view 'the release engine-view, second build'
  $t3 = Invoke-Gate 'batchT3' ($busyGreen + @{ budgets = @(@{ exit = 4; busy = @('r1') }, @{ exit = 0 }) }) @('-Skip', 'linux') 'carry'
  Test-That 'a changed binary flies; a run busy at the front flies once more by itself after the suites, and the verdict says which flight the step rests on (T252)' {
    $front = Get-CallTime $t3.Calls 'frame-budget -Preset msvc-release -WaitQuiet'
    $end = Get-CallTime $t3.Calls 'frame-budget -Preset msvc-release -Run r1 '
    $t3.Code -eq 0 -and $t3.Verdict.states.budgets -eq 'green' -and $front -lt (Get-CallTime $t3.Calls 'dev build -Preset msvc-debug') -and
      $end -gt (Get-CallTime $t3.Calls 'test-start msvc-release') -and $end -gt (Get-CallTime $t3.Calls 'check-no-listeners') -and
      $end -lt (Get-CallTime $t3.Calls 'device=titanxp') -and (@($t3.Verdict.budgets.rests_on) -join ',') -eq 'front,end' -and
      (@($t3.Verdict.budgets.flights | ForEach-Object { "$($_.at) $($_.exit)" }) -join ',') -eq 'front 4,end 0' -and
      $t3.Verdict.budgets.inputs.digest -ne $t1.Verdict.budgets.inputs.digest -and -not $t3.Verdict.budgets.PSObject.Properties['carried_from']
  }
  Write-Text (Join-Path $repo 'content/test-scenes/s/m.bin') 'mesh bytes, edited'
  Invoke-TGit $repo @('commit', '-q', '-am', 'a scene''s buffer changed') | Out-Null
  $t4 = Invoke-Gate 'batchT4' ($busyGreen + @{ budgets = 0 }) @('-Skip', 'linux') 'carry'
  Test-That 'a changed input the budgets read (a buffer a scene''s glTF names) flies, over the same binary (T252)' {
    $t4.Code -eq 0 -and ($t4.Calls -match 'frame-budget').Count -eq 1 -and $t4.Verdict.states.budgets -eq 'green' -and
      $t4.Verdict.budgets.inputs.digest -ne $t3.Verdict.budgets.inputs.digest -and
      $t4.Verdict.budgets.inputs.files.'content/test-scenes/s/m.bin' -ne $t3.Verdict.budgets.inputs.files.'content/test-scenes/s/m.bin'
  }
  $t5 = Invoke-Gate 'batchT5' $busyGreen @('-Skip', 'linux,budgets') 'carry'
  $t6 = Invoke-Gate 'batchT6' @{ budgets = 1 } @('-Skip', 'linux', '-Completes', (Join-Path $t5.Logs 'batchT5-gate.verdict.json')) 'carry'
  Test-That 'a -Completes whose binary and inputs are the bytes another verdict flew carries the step from it, after its release build, and flies nothing (T252)' {
    $t5.Code -eq 0 -and $t5.Verdict.states.budgets -eq 'skipped' -and
      $t6.Code -eq 0 -and $t6.Verdict.green -and ($t6.Calls -match 'frame-budget').Count -eq 0 -and ($t6.Calls -match 'dev build -Preset msvc-release').Count -eq 1 -and
      $t6.Verdict.states.budgets -eq 'green' -and $t6.Verdict.budgets.carried_batch -eq 'batchT4' -and $t6.Verdict.sources.budgets[0].batch -eq 'batchT4' -and
      $t6.Verdict.completes -eq (Join-Path $t5.Logs 'batchT5-gate.verdict.json')
  }
  Test-That 'after-gate says a carried step''s source (T252)' {
    $mainT6 = Join-Path $base 'main-t6'
    & git clone -q $repo $mainT6 2>$null
    $o = (Invoke-TestScript $afterScript -Gate $repo -Main $mainT6 -Verdict (Join-Path $t6.Logs 'batchT6-gate.verdict.json') -CopyTo (Join-Path $base 't6-copy') -Install (Join-Path $base 't6-install') -Sdk (Join-Path $base 't6-sdk')).Out
    $o -match "batchT6's budgets were carried from .*batchT4-gate\.verdict\.json \(batchT4\)"
  }
  # A red from a run that did not measure, then a gate of the same bytes in the same -Logs.
  $t7 = Invoke-Gate 'batchT7' ($busyGreen + @{ budgets = @(@{ exit = 1; failed = @('r2') }) }) @('-Skip', 'linux') 'carry-failed'
  $t8 = Invoke-Gate 'batchT8' ($busyGreen + @{ budgets = 0 }) @('-Skip', 'linux') 'carry-failed'
  Test-That 'a red from a run that failed is not carried: a gate of the same bytes flies it again (T252, M1)' {
    $t7.Code -eq 1 -and $t7.Verdict.states.budgets -eq 'red' -and -not $t7.Verdict.budgets.inputs.carryable -and
      (@($t7.Verdict.budgets.inputs.why) -join ' ') -match 'did not measure: r2 failed' -and
      $t8.Code -eq 0 -and ($t8.Calls -match 'frame-budget').Count -eq 1 -and $t8.Verdict.states.budgets -eq 'green' -and
      $t8.Verdict.budgets.inputs.digest -eq $t7.Verdict.budgets.inputs.digest
  }

  # ---- T260: the occupancy step over the real tool ------------------------------------------------
  # A stand-in tree holding the real tools/gpu-pass-metrics.ps1 and tools/lib, a stand-in GPU lock
  # that runs the wrapper it is given, a budget file with three occupancy flights, and a stand-in
  # nsys (ENGINE_NSYS) and nvidia-smi (ENGINE_BOARD_POWER_SMI) outside it: no device, no capture.
  # The stand-in nsys keys on the flight's folder: `present` captures and exports three frames' worth
  # of the read by starts' fixture (tools/gpu-pass-metrics.Tests.ps1, New-Starts); `refuse` leaves a
  # raw file and refuses for want of a permission; `noframes` captures records with no zones. Every
  # raw file (the report, the export, the stats' database, the refusal's stream) must be gone.
  $repo = Join-Path $base 'repo-occupancy'
  New-GateRepo $repo
  Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'gpu-pass-metrics.ps1') -Destination (Join-Path $repo 'tools/gpu-pass-metrics.ps1') -Force
  New-Item -ItemType Directory -Force -Path (Join-Path $repo 'tools/lib') | Out-Null
  Copy-Item -Path (Join-Path $PSScriptRoot 'lib/*') -Destination (Join-Path $repo 'tools/lib') -Recurse -Force
  Write-Text (Join-Path $repo 'tools/gpu-lock.ps1') @'
param([string]$Action, [int]$Minutes, [int]$TimeoutMinutes = 240, [string]$Purpose, [string]$Exec)
# `lockbusy`: a card someone else keeps past the wait the step asked for, so the wrapper never runs.
if ($Exec -match 'lockbusy') { "gpu-lock: gave up after $TimeoutMinutes minutes; the card is held"; exit 1 }
# test-child: direct, since this is the stand-in lock tool's own text.
& pwsh -NoProfile -File (($Exec -replace '^pwsh -NoProfile -File ', '').Trim("'"))
exit $LASTEXITCODE
'@
  $quiet = '"quiet":{"min_free_gb":0,"min_card_free_gb":0,"max_busy_pct":101}'
  $flight = { param($id) '{"id":"' + $id + '","run":"r1","width":64,"height":64,"args":["--tunable","x=1"],"delay_s":1,"duration_s":1,"warm_frames":0,' + $quiet + '}' }
  # `noisy` (T266): a card never quiet by its own check (busy at 0 % or more), looked at every second
  # for at most two: not run, the lock never asked for.
  # `present` carries limits (T262) its zones keep, but trace's warps (50) under its 60 at the same
  # milliseconds: judged green, the fall named; the stand-in's records carry no summary with `quiet`,
  # so the flight is not known quiet (T276), which a green does not need.
  $present = (& $flight 'present'); $present = $present.Substring(0, $present.Length - 1) + ',"limits":{"frame_ms":11,"zones":{"resolve":{"ms":6,"issue":10,"warps":10},"trace":{"ms":3,"issue":10,"warps":60}}}}'
  $noisy = '{"id":"noisy","run":"r1","width":64,"height":64,"delay_s":1,"duration_s":1,"warm_frames":0,"quiet":{"min_free_gb":0,"min_card_free_gb":0,"max_busy_pct":0,"wait_s":2,"look_s":1}}'
  Write-Text (Join-Path $repo 'content/budgets/frame-budgets.json') ('{"format":"engine.frame-budgets.v2","machine":{"device":"stand-in"},' +
    '"tolerance":{"gpu":{"median":{"pct":10,"ms":0.05},"p99":{"pct":20,"ms":0.4}},"cpu":{"median":{"pct":25,"ms":0.1},"p99":{"pct":50,"ms":0.5}}},' +
    '"occupancy":[' + ($present, (& $flight 'refuse'), (& $flight 'noframes'), (& $flight 'lockbusy'), $noisy -join ',') + '],' +
    '"runs":[{"id":"r1","scene":"content/test-scenes/s/scene.json","path":"content/test-scenes/s/path.json","width":16,"height":16,' +
    '"budgets":{"unlocked":{"gpu_ms":{"total":{"median":1,"p99":2}},"baseline":{"by":"t","reason":"t","date":"2026-12-01"}}}}]}')
  Write-Text (Join-Path $repo 'content/test-scenes/s/scene.json') '{}'
  Write-Text (Join-Path $repo 'content/test-scenes/s/path.json') '{"keys":[]}'
  Invoke-TGit $repo @('add', '.') | Out-Null
  Invoke-TGit $repo @('commit', '-q', '-m', 'the real occupancy tool and its budget file') | Out-Null
  Write-Text (Join-Path $repo ('build/msvc-release/bin/engine-view' + $(if ($IsWindows) { '.exe' } else { '' }))) 'the release engine-view'
  $standins = Join-Path $base 'occupancy-standins'
  Write-Text (Join-Path $standins 'smi.ps1') @'
# A script is handed `a,b,c` as an array, where nvidia-smi gets the text: read the words flattened.
$all = @($args | ForEach-Object { $_ }) -join ' '
if ($all -match 'memory\.total' -and $all -match 'nounits' -and $all -notmatch 'timestamp') { '0, 1000, 32000'; exit 0 }
if ($all -match '-lms') { exit 0 }
'stand-in GPU, 0, 0, 0'
'@
  Write-Text (Join-Path $standins 'nsys.ps1') @'
$state = $env:GATE_STANDIN_STATE
function Log([string]$what) { Set-Content -LiteralPath (Join-Path $state "call-$([guid]::NewGuid().ToString('N')).log") ("{0} {1}" -f (Get-Date).ToString('HH:mm:ss.fff'), $what) }
if ($args[0] -eq '--version') { 'NVIDIA Nsight Systems version stand-in'; exit 0 }
$o = ''; $bench = ''
for ($i = 0; $i -lt $args.Count; $i++) { if ($args[$i] -eq '-o') { $o = $args[$i + 1] }; if ($args[$i] -eq '--benchmark') { $bench = $args[$i + 1] } }
$dir = Split-Path -Parent $o; $id = Split-Path -Leaf $dir
Log "nsys $($args[0]) $id"
$S = 5000000000000
if ($args[0] -eq 'profile') {
  if ($id -eq 'refuse') { Set-Content -LiteralPath "$o.qdstrm" 'raw stream'; 'ERR_NVGPUCTRPERM - The user does not have permission to access NVIDIA GPU Performance Counters on the target device.'; exit 1 }
  Set-Content -LiteralPath "$o.nsys-rep" 'a raw report, which holds the environment'
  $zones = if ($id -eq 'noframes') { '[]' } else { '[{"name":"cull","start_ms":0.0,"ms":1.0},{"name":"trace","start_ms":1.0,"ms":2.0},{"name":"resolve","start_ms":3.0,"ms":5.0},{"name":"accumulate","start_ms":8.0,"ms":1.5}]' }
  $recs = foreach ($f in 0..2) { '{"frame":' + $f + ',"gpu_ms":{"cull":1.0,"trace":2.0,"resolve":5.0,"total":9.5},"gpu_frame":{"span_ms":10.0,"idle_ms":0.0,"first_ns":' + ($S + 1000000 + 10000000 * $f) + ',"zones":' + $zones + '}}' }
  [IO.File]::WriteAllLines($bench, [string[]]$recs)
  exit 0
}
if ($args[0] -eq 'export') {
  $type = 281479271677952
  $names = [ordered]@{ 6 = 'GR Active [Throughput %]'; 7 = 'SMs Active [Throughput %]'; 8 = 'SM Issue [Throughput %]'; 10 = 'Vertex/Tess/Geometry Warps in Flight [Throughput %]'
                       13 = 'Pixel Warps in Flight [Throughput %]'; 16 = 'Compute Warps in Flight [Throughput %]'; 19 = 'DRAM Read Bandwidth [Throughput %]'; 20 = 'DRAM Write Bandwidth [Throughput %]' }
  $rows = [System.Collections.Generic.List[string]]::new()
  $rows.Add(('{{"localTime":"2026-12-01T22:00:00","systemClockNs":{0},"table":"TARGET_INFO_SESSION_START_TIME"}}' -f $S))
  foreach ($kv in $names.GetEnumerator()) { $rows.Add(('{{"metricId":{0},"metricName":"{1}","table":"TARGET_INFO_GPU_METRICS","typeId":{2}}}' -f $kv.Key, $kv.Value, $type)) }
  for ($k = 0; $k -le 60; $k++) {
    $t = 1100000 + 500000 * ($k + 1); $l = $k % 20
    $v = if ($k -eq 60) { @(1, 0, 0, 5) } elseif ($l -lt 2) { @(11, 0, 20, 81) } elseif ($l -lt 6) { @(12, 0, 50, 82) } elseif ($l -lt 16) { @(15, 20, 0, 83) } elseif ($l -lt 19) { @(44, 0, 30, 84) } else { @(1, 0, 0, 5) }
    foreach ($m in @(@(6, $v[3]), @(7, 90), @(8, $v[0]), @(10, 0), @(13, $v[1]), @(16, $v[2]), @(19, 4), @(20, 2))) {
      $rows.Add(('{{"metricId":{0},"table":"GPU_METRICS","timestamp":{1},"typeId":{2},"value":{3}.0}}' -f $m[0], $t, $type, $m[1]))
    }
  }
  [IO.File]::WriteAllLines($o, $rows)
  exit 0
}
if ($args[0] -eq 'stats') { Set-Content -LiteralPath (Join-Path $dir 'profile.sqlite') 'a raw database'; exit 0 }
exit 0
'@
  $env:ENGINE_NSYS = Join-Path $standins 'nsys.ps1'
  $env:ENGINE_BOARD_POWER_SMI = Join-Path $standins 'smi.ps1'
  try {
    $q1 = Invoke-Gate 'batchQ1' ($busyGreen + @{ budgets = 0 }) @('-Skip', 'linux') 'occupancy'
    $byId = @{}; foreach ($e in @($q1.Verdict.occupancy.entries)) { $byId[$e.id] = $e }
    $qOut = Join-Path $q1.Logs 'batchQ1-occupancy'
    Test-That 'the occupancy step flies the budget file''s flights through the real tool and records each, deciding nothing: the gate is green (T260)' {
      $q1.Code -eq 0 -and $q1.Verdict.green -and $q1.Verdict.occupancy.recorded -eq 'yes' -and @($q1.Verdict.occupancy.entries).Count -eq 5 -and
        ($q1.Calls -match 'nsys profile (present|refuse|noframes)').Count -eq 3
    }
    Test-That 'a card''s lock not had within the step''s 30 minutes: not run, nothing flown, the lock asked for no more (T260''s read)' {
      $byId['lockbusy'].state -eq 'not run' -and $byId['lockbusy'].why -match 'lock was not had within 30 minutes' -and
        (@($byId['lockbusy'].lines) -join ' ') -match 'gave up after 30 minutes' -and
        ($q1.Calls -match 'nsys profile lockbusy').Count -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $qOut 'lockbusy/state.txt'))
    }
    Test-That 'present: recorded and reduced, by starts on a checked tie, the resolve''s row as the read prints it (T260)' {
      $res = @($byId['present'].occupancy.zones | Where-Object { $_.zone -eq 'resolve' })[0]
      $byId['present'].state -eq 'recorded' -and $byId['present'].occupancy.tie_checked -and $res.ms -eq 5 -and $res.instants -eq 30 -and $res.issue.p50 -eq 15 -and
        (Test-Path -LiteralPath (Join-Path $qOut 'present/read.txt')) -and (Test-Path -LiteralPath (Join-Path $qOut 'present/frames.jsonl')) -and
        $q1.Out -match 'OCCUPANCY present: recorded: 3 frames of 10\.00 ms, tie checked; resolve 5\.00 ms'
    }
    Test-That 'the tool refusing for a permission: not run, its one line, never retried (T260)' {
      $byId['refuse'].state -eq 'not run' -and $byId['refuse'].why -match 'permission' -and (@($byId['refuse'].lines) -join ' ') -match 'ERR_NVGPUCTRPERM' -and
        ($q1.Calls -match 'nsys profile refuse').Count -eq 1
    }
    Test-That 'a capture that reads no frames: no frames, and why (T260)' {
      $byId['noframes'].state -eq 'no frames' -and $byId['noframes'].why -match 'renderer\.frame\.zones'
    }
    Test-That 'the raw files are gone in each, deleted by the step itself and named: the report, the export, the refusal''s stream (T260)' {
      @(Get-ChildItem -LiteralPath $qOut -Recurse -File | Where-Object { $_.Name -match '\.(nsys-rep|qdstrm|sqlite)$|^profile\.jsonl$' }).Count -eq 0 -and
        (@($byId['present'].raw_deleted) -join ',') -match 'profile\.jsonl' -and (@($byId['present'].raw_deleted) -join ',') -match 'profile\.nsys-rep' -and
        (@($byId['refuse'].raw_deleted) -join ',') -match 'profile\.qdstrm' -and
        (@($byId['noframes'].raw_deleted) -join ',') -match 'profile\.nsys-rep' -and @($q1.Verdict.occupancy.raw_left_by_the_step).Count -eq 0
    }
    # T287: the read exports the capture once. `nsys stats` (a second export, to SQLite, that nothing
    # reads) runs only under `read -Stats`, so the step never asks for it and no database is made.
    # And the entry's table carries what the read cost (`reduction`): the stand-in's export is the
    # session's start, 8 names and 61 instants of 8 metrics, 497 lines.
    Test-That 'the step''s read exports once: no nsys stats, no database made, and the read''s cost in the entry (T287)' {
      $red = $byId['present'].occupancy.reduction
      ($q1.Calls -match 'nsys stats').Count -eq 0 -and ($q1.Calls -match 'nsys export present').Count -eq 1 -and
        (@($byId['present'].raw_deleted) -join ',') -notmatch 'profile\.sqlite' -and
        $null -ne $red -and $red.seconds -gt 0 -and $red.lines -eq 497 -and $red.metric_rows -eq 488 -and $red.instants -eq 61 -and $null -ne $red.phases.parse
    } { $q1.Calls; $byId['present'].occupancy.reduction | ConvertTo-Json -Depth 3 -Compress }
    $env:ENGINE_NSYS = Join-Path $standins 'no-such-nsys.exe'
    $q2 = Invoke-Gate 'batchQ2' ($busyGreen + @{ budgets = 0 }) @('-Skip', 'linux') 'occupancy-absent'
    Test-That 'the capture tool absent: every flight not run with its one line, nothing captured, nothing left, the gate green (T260)' {
      $q2.Code -eq 0 -and @($q2.Verdict.occupancy.entries | Where-Object { $_.state -eq 'not run' -and $_.why -match 'the capture tool is absent' }).Count -eq 5 -and
        ($q2.Calls -match 'nsys ').Count -eq 0 -and @(Get-ChildItem -LiteralPath (Join-Path $q2.Logs 'batchQ2-occupancy') -Recurse -File | Where-Object { $_.Name -ne 'occupancy.json' }).Count -eq 0
    }
    $q3 = Invoke-Gate 'batchQ3' ($busyGreen + @{ budgets = 0 }) @('-Skip', 'linux,occupancy') 'occupancy-absent'
    Test-That '-Skip occupancy leaves the step out and says so (T260)' { $q3.Code -eq 0 -and $q3.Verdict.occupancy.recorded -eq 'skipped' -and -not (Test-Path -LiteralPath (Join-Path $q3.Logs 'batchQ3-occupancy')) }
    Test-That 'a machine never quiet within the wait: not run, how long it waited and what it saw, the lock never asked for (T266)' {
      $n = $byId['noisy']
      $n.state -eq 'not run' -and $n.why -match 'not quiet within 2 s \(\d+ looks 1 s apart; the last: the card 0 % busy, 30\.3 GB of it free' -and $n.why -match 'the lock was not asked for' -and
        -not $n.quiet_wait.quiet -and $n.quiet_wait.looks -ge 2 -and @($n.quiet_wait.seen).Count -eq $n.quiet_wait.looks -and -not (@($n.quiet_wait.seen) | Where-Object { $_.quiet }) -and
        ($q1.Calls -match 'nsys profile noisy').Count -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $qOut 'noisy/state.txt'))
    }
    Test-That 'limits judged through the real tool: green, the fall at the same milliseconds named, the flight''s own summary read for quiet (T262, T276)' {
      $l = $byId['present'].limits
      $l.state -eq 'green' -and -not $l.quiet -and $l.quiet_why -eq 'the flight''s summary records no quiet field' -and @($l.over).Count -eq 0 -and
        (@($l.falls) -join ';') -eq 'trace warps in flight 50% under its 60% at the same milliseconds' -and $q1.Verdict.occupancy.state -eq 'green' -and
        $q1.Out -match 'OCCUPANCY present: recorded: .*; limits green; named: trace warps in flight 50% under its 60% at the same milliseconds' -and
        $null -eq $byId['refuse'].limits
    }
    Test-That 'a machine quiet at the first look: one look, no wait, then the flight (T266)' {
      $byId['present'].quiet_wait.quiet -and $byId['present'].quiet_wait.looks -eq 1 -and $byId['present'].quiet_wait.seen[0].busy_pct -eq 0 -and $byId['present'].quiet_wait.seen[0].card_free_gb -ge 30
    }
    # T266: the column is `skipped` with why, never absent, when the budgets are not flown: skipped, the
    # release build failed (the gate's own, and a follow-up's: batchR and batchI2 above).
    $q4 = Invoke-Gate 'batchQ4' ($busyGreen + @{ budgets = 0; 'build-fails' = @{ 'msvc-release' = 3 } }) @('-Skip', 'linux') 'occupancy-absent'
    Test-That 'the budgets not flown: the occupancy column reads skipped with why, never absent (T266)' {
      $q4.Code -eq 1 -and $q4.Verdict.occupancy.recorded -eq 'skipped' -and $q4.Verdict.occupancy.why -match 'the release build failed' -and $q4.Out -match 'OCCUPANCY skipped: the release build failed' -and
        $rv.Verdict.occupancy.recorded -eq 'skipped' -and $rv.Verdict.occupancy.why -match 'the budgets are skipped' -and
        $i2.Verdict.occupancy.recorded -eq 'skipped' -and $i2.Verdict.occupancy.why -match 'follow-up''s release build failed'
    }
  } finally {
    Remove-Item Env:ENGINE_NSYS, Env:ENGINE_BOARD_POWER_SMI -ErrorAction SilentlyContinue
  }
  $repo = $mainRepo

  # ---- after the gate ----------------------------------------------------------------------------
  $afterState = Set-Scenario 'after' @{ 'sdk-writes' = 'sdk-stray.txt' }
  $origin = Join-Path $base 'origin.git'
  $main = Join-Path $base 'main'
  & git init -q --bare -b main $origin
  & git clone -q $origin $main 2>$null
  # after-gate commits on main as whoever main's checkout says, which on the coordinator's machine
  # is its user's own setting. The scratch main is given one of its own: a machine that has none
  # (a hosted runner, roadmap T385) refused both of after-gate's commits, and four cases here
  # failed for it with nothing printed. The gate worktree below reads the same file.
  Invoke-TGit $main @('config', 'user.name', 't') | Out-Null
  Invoke-TGit $main @('config', 'user.email', 't@example.com') | Out-Null
  Invoke-TGit $main @('config', 'commit.gpgsign', 'false') | Out-Null
  # What a failed after-gate case prints: the lines of its steps that commit and push.
  $afterSaw = { param([string]$text) @($text -split "`r?`n" | Where-Object { $_ -match '^(FOLD|COSTS|PUSH|AFTER|after-gate)' }) }
  Invoke-TGit $main @('pull', '-q', $repo, 'main') | Out-Null
  Invoke-TGit $main @('push', '-q', 'origin', 'main') | Out-Null
  $gateTree = Join-Path $base 'gate'
  Invoke-TGit $main @('worktree', 'add', '-q', '-b', 'gate', $gateTree) | Out-Null
  Write-Text (Join-Path $gateTree 'tools/structure-raises/T1.json') '{"row":"T1"}'
  Write-Text (Join-Path $gateTree 'feature.txt') 'the batch'
  Invoke-TGit $gateTree @('add', '.') | Out-Null
  Invoke-TGit $gateTree @('commit', '-q', '-m', 'the batch') | Out-Null
  $gtip = Invoke-TGit $gateTree @('rev-parse', 'HEAD')
  $bin = Join-Path $gateTree 'build/msvc-release/bin'
  foreach ($n in 'engine-view.exe', 'engine-view.pdb', 'engine-cli.exe', 'schemac.exe', 'game/sandbox.dll') { Write-Text (Join-Path $bin $n) "bytes of $n" }
  Write-Text (Join-Path $gateTree 'build/msvc-release/shell/index.html') '<html></html>'
  $av = Join-Path $base 'after-logs'
  $verdictA = Join-Path $av 'bA-gate.verdict.json'
  # T250: two parted tests in the gate's msvc-debug build; x.2 gave up in the suite and passed on its
  # second look, so x is written only with that look's log, and y.2 ran nowhere, so y is not written.
  # x's lines are as CMake writes them from 4.4, the name quoted, and y's as it did before, in
  # brackets (roadmap T385): the rows written below are x's, so the quoted form is the one read.
  Write-Text (Join-Path $gateTree 'build/msvc-debug/CTestTestfile.cmake') ((@('x.1', 'x.2' | ForEach-Object { "add_test(`"$_`" `"t`" `"--duration=true`" [[--source-file=*/a.cpp,*\a.cpp]])" }) +
      @('y.1', 'y.2' | ForEach-Object { "add_test([=[$_]=] `"t`" `"--duration=true`" [=[--source-file=*/a.cpp,*\a.cpp]=])" })) -join "`n")
  $suiteLog = Join-Path $av 'bA-msvc-debug-suite-LastTest-1.log'; Write-Text $suiteLog (Format-CTestLog @('x.1:passed', 'x.2:gaveup', 'y.1:passed'))
  $lookLog = Join-Path $av 'bA-msvc-debug-rerun-x.2-LastTest-2.log'; Write-Text $lookLog (Format-CTestLog @('x.2:passed'))
  # The suite's run kept its holds beside its log; the second look's did not (T273).
  $suiteHolds = Join-Path $av 'bA-msvc-debug-suite-holds.jsonl'; Write-Text $suiteHolds "{}`n"
  # Its occupancy column inconclusive (T328): after-gate keeps it in kept.json for the occupancy pair.
  Write-Text $verdictA (@{ batch = 'bA'; tip = $gtip; green = $true; red = @(); suites = @{ 'msvc-debug' = @{ logs = @($suiteLog, $lookLog) } }
                        occupancy = @{ recorded = 'yes'; state = 'inconclusive' } } | ConvertTo-Json -Depth 5)
  $install = Join-Path $base 'install'
  $copy = Join-Path $base 'bin-main'
  $sdk = Join-Path $base 'sdk'
  Write-Text (Join-Path $install 'engine-cli.exe') 'the old one, open in a session'
  # A running session's executable: on Windows a file opened with no sharing cannot be replaced, which
  # is what a running engine-view is to an install; elsewhere a lock is advisory and the case is not made.
  $held = if ($IsWindows) { [IO.File]::Open((Join-Path $install 'engine-cli.exe'), 'Open', 'Read', 'None') } else { $null }
  try {
    $a = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk -Trailer 'Co-Authored-By: t').Out
    $acode = $LASTEXITCODE
  } finally { if ($held) { $held.Dispose() } }
  $mainLog = @((Invoke-TGit $main @('log', '--format=%H %P %s', '-3')) -split "`n")
  Test-That 'after-gate fast-forwards main to the gated tip (no merge commit) and folds the raises in a commit of its own' {
    $mainLog[2] -like "$gtip *" -and (Invoke-TGit $main @('rev-list', '--merges', 'HEAD')) -eq '' -and $mainLog[1] -match "Fold bA's raises into the structure ceilings" -and
      -not (Test-Path -LiteralPath (Join-Path $main 'tools/structure-raises/T1.json')) -and (Invoke-TGit $main @('log', '-1', '--format=%B')) -match 'Co-Authored-By: t'
  } { & $afterSaw $a }
  Test-That 'after-gate writes the parted tests'' cost rows from the msvc-debug logs, second looks included, for a test every part of which ran, and commits them (T250)' {
    $rows = @(Get-Content -LiteralPath (Join-Path $main 'cmake/test-costs.txt'))
    $mainLog[0] -match "Gate bA's test costs: x from its msvc-debug logs" -and $rows -contains 'x stand_in.cpp 1  # bA-msvc-debug' -and
      -not ($rows -match '^y ') -and $rows -contains 'old kept.cpp 5  # earlier' -and
      @(Get-ChildItem -LiteralPath $afterState -Filter 'call-*.log' | Where-Object { (Get-Content -LiteralPath $_.FullName -Raw) -match 'test-costs -Predict .*-Budget 600' }).Count -eq 1 -and
      @(Get-ChildItem -LiteralPath $afterState -Filter 'call-*.log' | Where-Object { (Get-Content -LiteralPath $_.FullName -Raw) -match "test-costs -Log \S*LastTest-1\.log,\S*LastTest-2\.log -Label bA-msvc-debug,bA-msvc-debug -Tests x " }).Count -eq 1
  } { & $afterSaw $a }
  Test-That 'after-gate hands the writer the holds log kept beside each msvc-debug log that has one, so an end-to-end part''s children''s waits come off (T273)' {
    @(Get-ChildItem -LiteralPath $afterState -Filter 'call-*.log' | Where-Object { (Get-Content -LiteralPath $_.FullName -Raw) -match "test-costs -Log .* -Holds \S*[\\/]bA-msvc-debug-suite-holds\.jsonl( |$)" }).Count -eq 1 -and
      @(Get-ChildItem -LiteralPath $afterState -Filter 'call-*.log' | Where-Object { (Get-Content -LiteralPath $_.FullName -Raw) -match 'rerun-x\.2-holds' }).Count -eq 0
  }
  Test-That 'after-gate copies the release binaries out, installs what is not in use, and reports and leaves what is' {
    (Test-Path -LiteralPath (Join-Path $copy 'schemac.exe')) -and (Test-Path -LiteralPath (Join-Path $install 'engine-view.exe')) -and
      (Test-Path -LiteralPath (Join-Path $install 'game/sandbox.dll')) -and (Test-Path -LiteralPath (Join-Path $install 'shell/index.html')) -and
      -not (Test-Path -LiteralPath (Join-Path $install 'schemac.exe')) -and
      $(if ($IsWindows) { $a -match 'NOT INSTALLED engine-cli\.exe' -and (Get-Content -LiteralPath (Join-Path $install 'engine-cli.exe') -Raw) -match 'the old one' -and $acode -eq 1 }
        else { $acode -eq 0 })
  }
  Test-That 'after-gate keeps beside the copy a record of the engine-view''s bytes and the gated commit, which a pair refuses as a reference while the verdict holds no green budgets (T253)' {
    Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
    $kr = Read-KeptBinary -Dir $copy
    $kj = Get-Content -LiteralPath (Join-Path $copy 'kept.json') -Raw | ConvertFrom-Json
    -not $kr.Ok -and $kr.Why -match "budgets '', not green" -and $kj.commit -eq $gtip -and $kj.batch -eq 'bA' -and $kj.engine_view_sha256 -eq (Get-FileHash -LiteralPath (Find-KeptEngineView -Dir $copy) -Algorithm SHA256).Hash.ToLowerInvariant() -and
      $kj.budgets.state -eq '' -and @($kj.budgets.pair_chains.PSObject.Properties).Count -eq 0 -and $a -match 'KEPT engine-view [0-9a-f]{16}, budgets not in the verdict, pair chains none, occupancy inconclusive' -and
      $kj.occupancy.recorded -eq 'yes' -and $kj.occupancy.state -eq 'inconclusive' -and $kr.OccupancyWhy -match "budgets '', not green"
  }
  Test-That 'after-gate exports the SDK in a directory of its own, never the gate worktree, and does not push without -Push' {
    (Test-Path -LiteralPath (Join-Path $sdk 'sdk.json')) -and $a -match 'PUSH not taken' -and (& git -C $origin rev-parse main) -ne $gtip -and
      -not (Test-Path -LiteralPath (Join-Path $gateTree 'sdk-stray.txt')) -and (Test-Path -LiteralPath (Join-Path $av 'bA-sdk-export.cwd/sdk-stray.txt')) -and
      $a -match 'SDK export left sdk-stray\.txt' -and @(Get-WorktreeDirt -Root $gateTree).Count -eq 0
  }
  # After the first run's cases, since running after-gate again installs what the first left.
  Set-Scenario 'after-costs' @{ 'costs-predict' = 3 } | Out-Null
  Write-Text $lookLog (Format-CTestLog @('x.2:passed', 'y.2:passed'))
  $beforeOver = Invoke-TGit $main @('rev-parse', 'HEAD')
  $originBefore = & git -C $origin rev-parse main
  $ao = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk -Push).Out; $aoCode = $LASTEXITCODE
  $originAfter = & git -C $origin rev-parse main
  # The later -Push cases need origin behind main again.
  & git -C $origin update-ref refs/heads/main $originBefore
  Test-That 'a new table with a part past the work a part has is not committed: main keeps its table, the step fails and says the count that fits (T250)' {
    $aoCode -eq 1 -and $ao -match 'COSTS OVER x\.1 is 700 s .*PARTS 2 fits it' -and $ao -match 'COSTS not committed' -and
      (Invoke-TGit $main @('rev-parse', 'HEAD')) -eq $beforeOver -and -not (@(Get-Content -LiteralPath (Join-Path $main 'cmake/test-costs.txt')) -match '^y ') -and
      (@(Get-Content -LiteralPath (Join-Path $av 'bA-test-costs.txt')) -contains 'y stand_in.cpp 1  # bA-msvc-debug') -and $ao -match 'AFTER exit 1: .*costs: a part past the work budget'
  }
  Test-That 'and that refusal does not hold -Push: main, the merge as gated, reaches origin, and the exit is still 1 (T250)' {
    $aoCode -eq 1 -and $ao -match 'PUSH main to origin \(the cost table''s step failed' -and $originAfter -eq $beforeOver -and $originBefore -ne $beforeOver
  }
  # A change of main's own to the table: refused and left as it is, nothing committed.
  Set-Scenario 'after-costs-dirty' @{} | Out-Null
  $tablePath = Join-Path $main 'cmake/test-costs.txt'
  Write-Text $tablePath ([IO.File]::ReadAllText($tablePath) + "local mine.cpp 9`n")
  $ad = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk).Out; $adCode = $LASTEXITCODE
  Test-That 'a table main holds a change of its own to is refused and left as it is, nothing committed (T250)' {
    $rows = @(Get-Content -LiteralPath $tablePath)
    $adCode -eq 1 -and $ad -match "COSTS refused: main's cmake/test-costs\.txt has a change of its own" -and (Invoke-TGit $main @('rev-parse', 'HEAD')) -eq $beforeOver -and
      $rows -contains 'local mine.cpp 9' -and -not ($rows -match '^y ')
  }
  Invoke-TGit $main @('checkout', '--', 'cmake/test-costs.txt') | Out-Null
  # A commit the repository refuses (a pre-commit hook here): main's table is put back as HEAD has it.
  $hooks = Join-Path $base 'refusing-hooks'
  Write-Text (Join-Path $hooks 'pre-commit') "#!/bin/sh`nexit 1`n"
  Invoke-TGit $main @('config', 'core.hooksPath', $hooks) | Out-Null
  $ah = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk).Out; $ahCode = $LASTEXITCODE
  Invoke-TGit $main @('config', '--unset', 'core.hooksPath') | Out-Null
  Test-That 'a cost commit the repository refuses leaves main''s table as HEAD has it, not the new one uncommitted (T250)' {
    $ahCode -eq 1 -and $ah -match "COSTS not committed: .*main's table put back as HEAD has it" -and (Invoke-TGit $main @('rev-parse', 'HEAD')) -eq $beforeOver -and
      (Invoke-TGit $main @('status', '--porcelain', '--', 'cmake/test-costs.txt')) -eq '' -and -not (@(Get-Content -LiteralPath $tablePath) -match '^y ')
  } { "exit $ahCode"; & $afterSaw $ah }
  Write-Text $lookLog (Format-CTestLog @('x.2:passed'))
  Set-Scenario 'after2' @{} | Out-Null
  Test-That 'after-gate refuses a red verdict and a verdict for another commit, and does nothing' {
    Write-Text (Join-Path $av 'red-gate.verdict.json') (@{ batch = 'red'; tip = $gtip; green = $false; red = @('suite msvc-debug') } | ConvertTo-Json)
    Write-Text (Join-Path $av 'old-gate.verdict.json') (@{ batch = 'old'; tip = '0000000000000000000000000000000000000000'; green = $true; red = @() } | ConvertTo-Json)
    $before = Invoke-TGit $main @('rev-parse', 'HEAD')
    $o1 = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict (Join-Path $av 'red-gate.verdict.json') -CopyTo $copy -Install $install -Sdk $sdk).Out; $c1 = $LASTEXITCODE
    $o2 = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict (Join-Path $av 'old-gate.verdict.json') -CopyTo $copy -Install $install -Sdk $sdk).Out; $c2 = $LASTEXITCODE
    $c1 -eq 2 -and $o1 -match 'was not green' -and $c2 -eq 2 -and $o2 -match 'the verdict is for' -and (Invoke-TGit $main @('rev-parse', 'HEAD')) -eq $before
  }
  Test-That 'after-gate refuses a gate worktree that is not clean at the gated commit' {
    Write-Text (Join-Path $gateTree 'feature.txt') 'changed after the gate'
    $o = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk).Out; $c = $LASTEXITCODE
    Invoke-TGit $gateTree @('checkout', '--', 'feature.txt') | Out-Null
    $c -eq 2 -and $o -match 'is not clean at its HEAD' -and $o -match 'feature\.txt'
  }
  Test-That 'with -Push, after-gate does not push when an earlier step failed (a -CopyTo it did not make is refused and left as it was)' {
    $foreign = Join-Path $base 'foreign'
    Write-Text (Join-Path $foreign 'keep.txt') 'someone else''s'
    $o = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $foreign -Install $install -Sdk $sdk -Push).Out; $c = $LASTEXITCODE
    $c -eq 1 -and $o -match 'COPY failed: .*not a copy this script made' -and $o -match 'PUSH not taken: an earlier step' -and
      (& git -C $origin rev-parse main) -ne (Invoke-TGit $main @('rev-parse', 'HEAD')) -and (Test-Path -LiteralPath (Join-Path $foreign 'keep.txt')) -and
      @(Get-ChildItem -LiteralPath $foreign -Force).Count -eq 1
  }
  Test-That 'with -Push, after-gate clears its own last copy and pushes main (here to a bare repository in the scratch directory)' {
    Write-Text (Join-Path $copy 'stale-from-an-earlier-batch.txt') 'old'
    $script:pushOut = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk -Push).Out
    $script:pushCode = $LASTEXITCODE; $o = $script:pushOut
    $script:pushCode -eq 0 -and $o -match 'PUSH main to origin' -and (& git -C $origin rev-parse main) -eq (Invoke-TGit $main @('rev-parse', 'HEAD')) -and
      -not (Test-Path -LiteralPath (Join-Path $copy 'stale-from-an-earlier-batch.txt')) -and (Test-Path -LiteralPath (Join-Path $copy 'schemac.exe'))
  } { "exit $script:pushCode"; & $afterSaw $script:pushOut }
  Test-That 'after-gate refuses a main checkout that is not on main' {
    Invoke-TGit $main @('switch', '-q', '-c', 'side') | Out-Null
    $o = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $verdictA -CopyTo $copy -Install $install -Sdk $sdk).Out; $c = $LASTEXITCODE
    Invoke-TGit $main @('switch', '-q', 'main') | Out-Null
    $c -eq 2 -and $o -match "is on 'side', not main"
  }
  Test-That 'after-gate refuses a gated tip that main cannot fast-forward to' {
    Write-Text (Join-Path $gateTree 'second.txt') 'the next batch'
    Invoke-TGit $gateTree @('add', '.') | Out-Null
    Invoke-TGit $gateTree @('commit', '-q', '-m', 'the next batch') | Out-Null
    $tip2 = Invoke-TGit $gateTree @('rev-parse', 'HEAD')
    Write-Text (Join-Path $main 'hand.txt') 'a commit on main the gate never saw'
    Invoke-TGit $main @('add', 'hand.txt') | Out-Null
    Invoke-TGit $main @('commit', '-q', '-m', 'by hand') | Out-Null
    $vb = Join-Path $av 'bB-gate.verdict.json'
    Write-Text $vb (@{ batch = 'bB'; tip = $tip2; green = $true; red = @() } | ConvertTo-Json)
    $before = Invoke-TGit $main @('rev-parse', 'HEAD')
    $o = (Invoke-TestScript $afterScript -Gate $gateTree -Main $main -Verdict $vb -CopyTo $copy -Install $install -Sdk $sdk).Out; $c = $LASTEXITCODE
    $c -eq 2 -and $o -match 'main is not an ancestor' -and (Invoke-TGit $main @('rev-parse', 'HEAD')) -eq $before
  }
  [void]$afterState
  Write-Host ("scenarios part: {0:N1} s" -f $scenarioClock.Elapsed.TotalSeconds)
  }
  Test-That 'no child was lost after the last check above' { $true }
}
finally {
  Remove-Item Env:GATE_STANDIN_SCENARIO, Env:GATE_STANDIN_STATE, Env:GATE_STANDIN_OWNER -ErrorAction SilentlyContinue
  if ($callersCache) { $env:ENGINE_TEST_PIPELINE_CACHE = $callersCache }
  if ($failures.Count -gt 0 -or $KeepTemp) { Write-Host "kept: $base" }
  else { Remove-Item -LiteralPath $base -Recurse -Force -ErrorAction SilentlyContinue }
}
Write-Host ''
if ($failures.Count -gt 0) { Write-Host "gate: $($failures.Count) of $checks checks failed" -ForegroundColor Red; exit 1 }
Write-Host ("gate: $checks checks passed ({0:N1} s)" -f $clock.Elapsed.TotalSeconds)
exit 0
