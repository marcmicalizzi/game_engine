#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/test-costs.ps1 and the deal it predicts. Runs under CTest as `tools.test_costs`.

.DESCRIPTION
  The table: writes two CTest logs in the shape LastTest.log has — the server's and a desktop
  preset's, two parts of one parted test, a test the run does not ask about, doctest's
  `--duration=true` lines, a printed wait for the GPU lock — and a case-to-file map, runs the tool,
  and reads the table it wrote: the seconds summed per file across the parts, the slowest log's
  seconds a file with that log's label, labels from the logs' names, whole seconds and never 0,
  rows ordered longest first, the leading comment and another test's rows kept, the named test's
  old rows replaced, a case no file holds left out and counted, and the same bytes from a rerun
  and from the logs given in the other order. Then the refusals: no log, a log without the test, a
  log without durations (exit 1), a label count that does not match (2), no arguments (2).

  The logs: tools/lib/CTestLogs.psm1's Save-CTestLog, which tools/dev.ps1's test verb calls after
  every ctest pass: a pass's LastTest.log copied under its time and its pass, nothing for a log the
  pass did not write, a second copy in one second beside the first, the newest -Keep kept, and a
  log of another name left alone.

  The deal: cmake/EngineTestDeal.cmake in script mode (`cmake -P`, -Cmake), over fixture tables:
  the costed files longest first to the least-loaded part, the uncosted ones round the parts by
  name after them, an empty table the name-order deal, a row ending in a comment read, and a
  malformed row refused; eight parts with a file longer than an eighth of the whole, and
  engine_view's own files by the committed table (T399). And `-Predict` over a hand-written
  CTestTestfile.cmake: each part's seconds as the build deals them and as the table would.

  The GPU chains (roadmap T89): engine_deal_gpu_chains in script mode over items with seconds, one
  without and a group named for its lock, over two chains and one; and `-Whole`, a whole test's
  `Test time` less its printed lock waits as a `<test> * <seconds>` row, the other rows kept, a test
  no log ran named, the tests a build labels `gpu` that are not parts, and its usage refusal.

  The chains' order (roadmap T398): engine_order_gpu_chain in script mode, the COST each of a
  chain's tests gets, and cmake/CheckChainOrder.cmake (the test build.chain_order) over CTest
  files written here: the tree it passes, each fault it refuses, and the no-driver run that may do
  without its chains, by its three marks together and by no two of them. Over the same files,
  cmake/CheckTestTimeouts.cmake (build.test_timeouts, T403): the tree it passes and each refusal.

  Every case writes into its own directory under the system temp directory, named by a GUID, so
  two copies of this script never share one.
#>
[CmdletBinding()]
param([switch]$KeepTemp, [string]$Cmake)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$tool = Join-Path $PSScriptRoot 'test-costs.ps1'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$scratch = Join-Path ([IO.Path]::GetTempPath()) "engine-test-costs-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $scratch | Out-Null
if (-not $Cmake) { $found = Get-Command cmake -ErrorAction SilentlyContinue; if ($found) { $Cmake = $found.Source } }

# $seen: what the check looked at, printed only when it fails, so a failure in a log nobody can
# run again says what it met (docs/ci/tool-output.md, "Two streams have no order between them").
function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$seen) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    if ($seen) { try { Write-Host "       saw: $(& $seen)" } catch { Write-Host '       saw: (unreadable)' } }
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

function Write-Text([string]$path, [string]$text) {
  [IO.File]::WriteAllText($path, ($text -replace "`r`n", "`n"), (New-Object System.Text.UTF8Encoding $false))
}

function Invoke-Tool([string[]]$toolArgs) {
  return (Invoke-TestScript $tool @toolArgs)
}

$server = @'
Start testing: Nov 10 01:00 Eastern Standard Time
----------------------------------------------------------
1/3 Testing: renderer.1
1/3 Test: renderer.1
Command: "D:/w/build/msvc-debug/systems/renderer/engine_renderer_tests.exe" "--duration=true" "--source-file=*a_tests.cpp,*c_tests.cpp"
Directory: D:/w/build/msvc-debug/systems/renderer
"renderer.1" start time: Nov 10 01:00 Eastern Standard Time
Output:
----------------------------------------------------------
01:00:01.000 info  renderer [t0] scene loaded ms=12.0
12.400000 s: a: the first case
0.300000 s: a: the second case
0.200000 s: c: the only case
0.100000 s: a case in no file
0.050000 s: c: the on01:00:02.000 info  renderer [t0] another thread's line inside the case's
0.040000 s: a: the 01:00:03.000 info  renderer [t0] a cut two cases begin with
[doctest] test cases: 4 | 4 passed | 0 failed | 0 skipped
<end of output>
Test time =  13.10 sec
----------------------------------------------------------
Test Passed.
2/3 Testing: flora
2/3 Test: flora
Command: "D:/w/build/msvc-debug/domain/flora/engine_flora_tests.exe" "--duration=true"
Output:
----------------------------------------------------------
99.000000 s: flora: not asked about
<end of output>
Test time =  99.00 sec
----------------------------------------------------------
Test Passed.
3/3 Testing: renderer.2
3/3 Test: renderer.2
Command: "D:/w/build/msvc-debug/systems/renderer/engine_renderer_tests.exe" "--duration=true" "--source-file=*b_tests.cpp"
Output:
----------------------------------------------------------
gpu-lock: waiting for the GPU lock, held by 'someone' (pid 1): a render (until 2026-11-10T01:30:00Z); gives up at 2026-11-10T01:30:00Z
gpu-lock: taken after 600 s
640.000000 s: b: the long one
1.600000 s: b: and another
<end of output>
Test time =  41.70 sec
----------------------------------------------------------
Test Passed.
'@

# The desktop's run of the same parts: file a slower than on the server, b faster.
$desktop = @'
1/2 Test: renderer.1
Command: "D:/w/build/msvc-debug/systems/renderer/engine_renderer_tests.exe" "--duration=true"
Output:
----------------------------------------------------------
19.600000 s: a: the first case
0.300000 s: a: the second case
0.100000 s: c: the only case
<end of output>
2/2 Test: renderer.2
Command: "D:/w/build/msvc-debug/systems/renderer/engine_renderer_tests.exe" "--duration=true"
Output:
----------------------------------------------------------
10.000000 s: b: the long one
<end of output>
'@

$map = @'
{ "renderer": { "a: the first case": "a_tests.cpp", "a: the second case": "a_tests.cpp",
                "c: the only case": "c_tests.cpp", "b: the long one": "b_tests.cpp",
                "b: and another": "b_tests.cpp" } }
'@

# The deal's fixture: five costed files (two of one cost) and two the table does not name.
$files = @('tiny.cpp', 'mid2.cpp', 'x_new.cpp', 'big.cpp', 'small.cpp', 'a_new.cpp', 'mid.cpp')
$fixtureTable = "# a fixture`nr big.cpp 100`nr mid.cpp 60`nr mid2.cpp 60`nr small.cpp 30  # a row may end in a comment`nr tiny.cpp 10`nother big.cpp 5000`n"

function Invoke-Deal([string]$table, [int]$parts, [string]$test = 'r', [string[]]$names = $files) {
  $probe = Join-Path $scratch "deal-$([guid]::NewGuid().ToString('N')).cmake"
  $script = @(
    "include(`"$(($repo -replace '\\', '/'))/cmake/EngineTestDeal.cmake`")",
    "engine_read_test_costs(`"$(($table -replace '\\', '/'))`")",
    "engine_deal_test_files($test $parts `"$($names -join ';')`" d)",
    "foreach(k RANGE 0 $($parts - 1))",
    '  string(JOIN "," f ${d_${k}})',
    '  message(STATUS "part|${k}|${d_load_${k}}|${f}")',
    'endforeach()'
  ) -join "`n"
  Write-Text $probe $script
  $out = @(& $Cmake -P $probe 2>&1 | ForEach-Object { "$_" })
  return [pscustomobject]@{ Code = $LASTEXITCODE; Parts = @($out | Where-Object { $_ -like '-- part|*' } | ForEach-Object { $_.Substring(3) }); Out = ($out -join "`n") }
}

try {
  Write-Host 'test-costs tests'
  $serverLog = Join-Path $scratch 'LastTest-linux-server.log'
  $desktopDir = Join-Path $scratch 'msvc-debug/Testing/Temporary'
  New-Item -ItemType Directory -Force -Path $desktopDir | Out-Null
  $desktopLog = Join-Path $desktopDir 'LastTest.log'
  $mapPath = Join-Path $scratch 'map.json'
  $table = Join-Path $scratch 'test-costs.txt'
  Write-Text $serverLog $server
  Write-Text $desktopLog $desktop
  Write-Text $mapPath $map
  $seed = "# the table's comment`n#   <test> <basename> <whole seconds>`n`ngfx raster_tests.cpp 30  # linux-server`nrenderer old_tests.cpp 7  # old`n"
  Write-Text $table $seed

  # ---- one log, as before
  $r = Invoke-Tool @('-Log', $serverLog, '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  $rows = @([IO.File]::ReadAllLines($table))
  Test-That 'it writes the table and exits 0' { $r.Code -eq 0 }
  Test-That 'the comment block is kept, first' { $rows[0] -eq "# the table's comment" -and $rows[1] -eq '#   <test> <basename> <whole seconds>' }
  Test-That "another test's rows are kept, comment and all" { $rows -contains 'gfx raster_tests.cpp 30  # linux-server' }
  Test-That "the named test's old rows are replaced, a trailing comment and all" { -not ($rows | Where-Object { $_ -like 'renderer old_tests.cpp*' }) }
  Test-That "seconds are summed per file across the parts, longest first, each with the log's label (LastTest-<label>.log)" {
    $mine = @($rows | Where-Object { $_ -like 'renderer *' })
    ($mine -join '|') -eq 'renderer b_tests.cpp 42  # linux-server|renderer a_tests.cpp 13  # linux-server|renderer c_tests.cpp 1  # linux-server'
  }
  Test-That 'a file that took a fraction of a second still counts, as 1' { $rows -contains 'renderer c_tests.cpp 1  # linux-server' }
  Test-That 'a wait for the GPU lock comes off the case it was in (640 s less 600 waited)' { $rows -contains 'renderer b_tests.cpp 42  # linux-server' }
  Test-That 'a test the run did not ask about is not read' { -not ($rows | Where-Object { $_ -like 'flora *' }) }
  Test-That 'a case no file holds is left out and counted, and so is a cut name two cases begin with' { $r.Out.Contains("'a case in no file' is in no file") -and $r.Out.Contains("'a: the 01:00:03.000 info") -and $r.Out.Contains('2 case(s) left out') }
  Test-That "a case name cut by another thread's log line is mended when one case begins with the rest" { $r.Out.Contains('1 case name(s) cut by a log line and mended') -and -not $r.Out.Contains("'c: the on01") }

  # ---- two logs: the slowest a file, and whose
  Write-Text $table $seed
  $r = Invoke-Tool @('-Log', "$serverLog,$desktopLog", '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  $first = [IO.File]::ReadAllBytes($table)
  $rows = @([IO.File]::ReadAllLines($table))
  Test-That 'two logs: each file takes the slowest log, named by its label (a plain LastTest.log by its build directory)' {
    $r.Code -eq 0 -and (@($rows | Where-Object { $_ -like 'renderer *' }) -join '|') -eq 'renderer b_tests.cpp 42  # linux-server|renderer a_tests.cpp 20  # msvc-debug|renderer c_tests.cpp 1  # linux-server'
  }
  $r = Invoke-Tool @('-Log', "$serverLog,$desktopLog", '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That 'a rerun on the same logs writes the same bytes' { $r.Code -eq 0 -and [Convert]::ToBase64String([IO.File]::ReadAllBytes($table)) -eq [Convert]::ToBase64String($first) }
  Write-Text $table $seed
  $r = Invoke-Tool @('-Log', "$desktopLog,$serverLog", '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That 'the logs in the other order write the same bytes' { $r.Code -eq 0 -and [Convert]::ToBase64String([IO.File]::ReadAllBytes($table)) -eq [Convert]::ToBase64String($first) }
  Write-Text $table $seed
  $r = Invoke-Tool @('-Log', "$serverLog,$desktopLog", '-Label', 'titan-xp,rtx-5090', '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That '-Label names the logs instead' { $r.Code -eq 0 -and ([IO.File]::ReadAllLines($table) -contains 'renderer a_tests.cpp 20  # rtx-5090') }

  # ---- refusals
  $r = Invoke-Tool @('-Log', (Join-Path $scratch 'missing.log'), '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That 'no log is refused with 1' { $r.Code -eq 1 -and $r.Out.Contains('no log at') }
  $r = Invoke-Tool @('-Log', $serverLog, '-Tests', 'water', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That 'a log without the test is refused with 1' { $r.Code -eq 1 -and $r.Out.Contains('has none of the tests water') }
  $plain = Join-Path $scratch 'plain.log'
  Write-Text $plain (($server -split "`n" | Where-Object { $_ -notmatch ' s: ' }) -join "`n")
  $r = Invoke-Tool @('-Log', $plain, '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That 'a log without durations is refused with 1, and says why' { $r.Code -eq 1 -and $r.Out.Contains('--duration=true') }
  $r = Invoke-Tool @('-Log', "$serverLog,$desktopLog", '-Label', 'one', '-Tests', 'renderer', '-CaseFiles', $mapPath, '-Out', $table)
  Test-That 'a label count that does not match the logs is usage, 2' { $r.Code -eq 2 -and $r.Out.Contains('1 label(s) for 2 log(s)') }
  $r = Invoke-Tool @()
  Test-That 'no arguments is usage, 2' { $r.Code -eq 2 -and $r.Out.Contains('usage:') }

  # ---- -Holds: an end-to-end test's children's waits (T273)
  # Two end-to-end runs side by side, engine_view.1 (00:00 to 00:10) and engine_cli.gpu (00:05 to
  # 00:20), their stamps written in this machine's local time as CTest writes them, from UTC
  # instants, so the case reads the same in any zone. The holds: an engine-view child's 200 s wait
  # in engine_view's window alone; one of 40 s in both windows, which its name settles; an
  # engine-host child's 30 s in both, which nothing settles and stays in; a child of another build's
  # bin; and the test's own process's hold, which it prints itself and is not a child's.
  $t0 = [datetime]::SpecifyKind([datetime]'2026-11-10T06:00:00', 'Utc')
  $at = { param($min) [TimeZoneInfo]::ConvertTimeFromUtc($t0.AddMinutes($min), [TimeZoneInfo]::Local).ToString('MMM dd HH:mm', [cultureinfo]::InvariantCulture) }
  $e2e = @"
Start testing: $(& $at 0) Eastern Standard Time
----------------------------------------------------------
1/2 Testing: engine_view.1
1/2 Test: engine_view.1
Command: "D:/w/build/msvc-debug/apps/engine_view/engine_engine_view_tests.exe" "--duration=true" "--source-file=*v_tests.cpp,*w_tests.cpp"
Directory: D:/w/build/msvc-debug/apps/engine_view
"engine_view.1" start time: $(& $at 0) Eastern Standard Time
Output:
----------------------------------------------------------
300.000000 s: v: the long one
50.000000 s: w: a short one
<end of output>
Test time = 360.00 sec
----------------------------------------------------------
Test Passed.
"engine_view.1" end time: $(& $at 10) Eastern Standard Time
----------------------------------------------------------
2/2 Testing: engine_cli.gpu
2/2 Test: engine_cli.gpu
Command: "D:/w/build/msvc-debug/apps/engine_cli/engine_engine_cli_tests.exe" "--duration=true"
Directory: D:/w/build/msvc-debug/apps/engine_cli
"engine_cli.gpu" start time: $(& $at 5) Eastern Standard Time
Output:
----------------------------------------------------------
900.000000 s: cli: the only case
<end of output>
Test time = 900.00 sec
----------------------------------------------------------
Test Passed.
"engine_cli.gpu" end time: $(& $at 20) Eastern Standard Time
----------------------------------------------------------
"@
  $hold = {
    param($exe, $dir, $endMin, $held, $waited)
    $end = ([DateTimeOffset]$t0.AddMinutes($endMin)).ToUnixTimeMilliseconds()
    '{"end_unix_ms":' + $end + ',"event":"hold","exe":"' + $exe + '","held_ms":' + ($held * 1000) + ',"pid":1,"purpose":"gpu device: ' + $exe + ' in ' + $dir + '","started":"x","waited_ms":' + ($waited * 1000) + '}'
  }
  $bin = 'D:/w/build/msvc-debug/bin'
  $holdsPath = Join-Path $scratch 'e2e-holds.jsonl'
  Write-Text $holdsPath ((@(
    (& $hold 'engine-view.exe' $bin 4 10 200),
    (& $hold 'engine-view.exe' $bin 7 5 40),
    (& $hold 'engine-host.exe' $bin 7.5 5 30),
    (& $hold 'engine-view.exe' 'D:/other/build/msvc-debug/bin' 3 5 45),
    (& $hold 'engine_engine_view_tests.exe' 'D:/w/build/msvc-debug/apps/engine_view' 0.5 5 5)
  ) -join "`n") + "`n")
  $e2eLog = Join-Path $scratch 'LastTest-e2e.log'
  Write-Text $e2eLog $e2e
  $e2eMap = Join-Path $scratch 'e2e-map.json'
  Write-Text $e2eMap '{ "engine_view": { "v: the long one": "v_tests.cpp", "w: a short one": "w_tests.cpp" } }'
  $e2eTable = Join-Path $scratch 'e2e-costs.txt'
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Out', $e2eTable)
  $without = @([IO.File]::ReadAllLines($e2eTable))
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Holds', $holdsPath, '-Out', $e2eTable)
  $with = @([IO.File]::ReadAllLines($e2eTable))
  Test-That '-Holds: a child''s wait in one end-to-end run''s window comes off that run''s cases, as its own printed waits do (T273)' {
    $r.Code -eq 0 -and ($without -join '|') -eq 'engine_view v_tests.cpp 300  # e2e|engine_view w_tests.cpp 50  # e2e' -and
      ($with -join '|') -eq 'engine_view v_tests.cpp 100  # e2e|engine_view w_tests.cpp 10  # e2e'
  }
  Test-That '-Holds: a wait in two runs'' windows goes by the child''s name or is left in, and another build''s children and the test''s own hold are not read (T273)' {
    $r.Out.Contains("children's waits from 1 holds log(s): 2 taken off (240 s), 1 that no window or name settles left in")
  }
  # The same holds as a test's tree writes them since T397, each purpose ending with the test's name.
  $holdsNamed = Join-Path $scratch 'e2e-holds-named.jsonl'
  $named = [IO.File]::ReadAllText($holdsPath).Replace('","started":', ', test engine_view.1","started":')
  Write-Text $holdsNamed $named
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Holds', $holdsNamed, '-Out', $e2eTable)
  Test-That '-Holds: a purpose that ends with its test''s name gives the same directory, and so the same table (T397)' {
    $named.Contains('/bin, test engine_view.1"') -and $r.Code -eq 0 -and
      ((@([IO.File]::ReadAllLines($e2eTable)) -join '|') -eq ($with -join '|')) -and
      $r.Out.Contains("children's waits from 1 holds log(s): 2 taken off (240 s), 1 that no window or name settles left in")
  }
  # An engine-host child of 100 s inside engine_view.1's window alone, waiting beside the 200 s
  # one: the run's waits are their union, 200 s, not 300.
  $holdsInside = Join-Path $scratch 'e2e-holds-inside.jsonl'
  Write-Text $holdsInside ((& $hold 'engine-host.exe' $bin 3 5 100) + "`n")
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Holds', "$holdsPath,$holdsInside", '-Out', $e2eTable)
  Test-That '-Holds: children waiting side by side are one wait, their union, never their sum (T273)' {
    $r.Code -eq 0 -and ((@([IO.File]::ReadAllLines($e2eTable)) -join '|') -eq 'engine_view v_tests.cpp 100  # e2e|engine_view w_tests.cpp 10  # e2e') -and
      $r.Out.Contains("children's waits from 2 holds log(s): 3 taken off (240 s), 1 that no window or name settles left in")
  }
  # A second engine-view child of 300 s in both windows: the name would give engine_view.1 waits
  # whose union (200 + 300, the 40 inside the 300) is past its 360 s, which no run can have, so the
  # waits the name gave it are left in and the one its window alone gave it is taken.
  $holdsOver = Join-Path $scratch 'e2e-holds-over.jsonl'
  Write-Text $holdsOver ((& $hold 'engine-view.exe' $bin 10.5 5 300) + "`n")
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Holds', "$holdsPath,$holdsOver", '-Out', $e2eTable)
  Test-That '-Holds: waits a name gives a run past its own seconds are left in, and its window''s own are taken (T273)' {
    $r.Code -eq 0 -and ((@([IO.File]::ReadAllLines($e2eTable)) -join '|') -eq 'engine_view v_tests.cpp 100  # e2e|engine_view w_tests.cpp 50  # e2e') -and
      $r.Out.Contains("children's waits from 2 holds log(s): 1 taken off (200 s), 3 that no window or name settles left in")
  }
  $r = Invoke-Tool @('-Whole', '-Log', $e2eLog, '-Tests', 'engine_view.1,engine_cli.gpu', '-Holds', $holdsPath, '-Out', $e2eTable)
  Test-That '-Whole -Holds: a whole end-to-end test''s seconds less its children''s waits (T273)' {
    $r.Code -eq 0 -and (@([IO.File]::ReadAllLines($e2eTable)) -contains 'engine_view.1 * 120  # e2e') -and (@([IO.File]::ReadAllLines($e2eTable)) -contains 'engine_cli.gpu * 900  # e2e')
  }
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Holds', (Join-Path $scratch 'no-holds.jsonl'), '-Out', $e2eTable)
  Test-That '-Holds naming no file is refused with 1' { $r.Code -eq 1 -and $r.Out.Contains('no holds log at') }
  # A holds log a killed process left torn (a line cut short, the next one written onto it) and a line
  # with no end: each is skipped and counted, the rest read as before, and the writer still writes.
  $holdsTorn = Join-Path $scratch 'e2e-holds-torn.jsonl'
  Write-Text $holdsTorn ((@([IO.File]::ReadAllLines($holdsPath)) + @(
    ('{"end_unix_ms":17963224' + (& $hold 'engine-view.exe' $bin 8 5 20)),
    ((& $hold 'engine-view.exe' $bin 9 5 20) -replace '"end_unix_ms":\d+,', '')
  )) -join "`n")
  $tornTable = Join-Path $scratch 'e2e-costs-torn.txt'
  $r = Invoke-Tool @('-Log', $e2eLog, '-Tests', 'engine_view', '-CaseFiles', $e2eMap, '-Holds', $holdsTorn, '-Out', $tornTable)
  Test-That '-Holds: a torn or endless holds line is skipped and counted, and the rows are the readable lines'' (T273)' {
    $r.Code -eq 0 -and ((@([IO.File]::ReadAllLines($tornTable)) -join '|') -eq 'engine_view v_tests.cpp 100  # e2e|engine_view w_tests.cpp 10  # e2e') -and
      $r.Out.Contains("2 taken off (240 s), 1 that no window or name settles left in; 2 unreadable holds line(s) skipped, their waits left in")
  }

  # ---- each ctest pass's log under its own name (tools/lib/CTestLogs.psm1, tools/dev.ps1 test)
  Import-Module (Join-Path $PSScriptRoot 'lib/CTestLogs.psm1') -Force
  $bd = Join-Path $scratch 'logs-build'
  $tmp = Join-Path $bd 'Testing/Temporary'
  New-Item -ItemType Directory -Force -Path $tmp | Out-Null
  $last = Join-Path $tmp 'LastTest.log'
  Test-That 'no LastTest.log: nothing copied' { $null -eq (Save-CTestLog -BuildDir $bd -Pass 'all' -Started (Get-Date)) }
  Write-Text $last 'the first pass'
  (Get-Item -LiteralPath $last).LastWriteTime = (Get-Date).AddMinutes(-10)
  Test-That 'a LastTest.log older than the pass (ctest ran nothing): nothing copied' { $null -eq (Save-CTestLog -BuildDir $bd -Pass 'all' -Started (Get-Date)) }
  $t0 = [datetime]'2026-11-11T02:35:00'
  (Get-Item -LiteralPath $last).LastWriteTime = $t0.AddMinutes(1)
  $a = Save-CTestLog -BuildDir $bd -Pass 'all-invariant-no-driver' -Started $t0
  Write-Text $last 'the second pass'
  (Get-Item -LiteralPath $last).LastWriteTime = $t0.AddMinutes(2)
  $b = Save-CTestLog -BuildDir $bd -Pass 'all-rest' -Started $t0
  Test-That 'each pass is kept beside LastTest.log under its time and its name' {
    (Split-Path -Leaf $a) -eq 'LastTest-20261111-023500-all-invariant-no-driver.log' -and
    (Split-Path -Leaf $b) -eq 'LastTest-20261111-023500-all-rest.log' -and
    [IO.File]::ReadAllText($a) -eq 'the first pass' -and [IO.File]::ReadAllText($b) -eq 'the second pass'
  }
  $c = Save-CTestLog -BuildDir $bd -Pass 'all-rest' -Started $t0
  Test-That 'a second copy in the same second takes -2 and overwrites nothing' { (Split-Path -Leaf $c) -eq 'LastTest-20261111-023500-all-rest-2.log' -and [IO.File]::ReadAllText($b) -eq 'the second pass' }
  $gate = Join-Path $tmp 'LastTest-linux-server.log'
  Write-Text $gate 'a log copied in by hand'
  for ($i = 1; $i -le 5; $i++) {
    (Get-Item -LiteralPath $last).LastWriteTime = $t0.AddHours($i)
    Save-CTestLog -BuildDir $bd -Pass 'filter' -Started $t0.AddHours($i) -Keep 4 | Out-Null
  }
  $kept = @(Get-ChildItem -LiteralPath $tmp -File | Where-Object { $_.Name -match '^LastTest-\d{8}-\d{6}-' } | ForEach-Object Name | Sort-Object)
  Test-That 'only the newest -Keep copies stay, and a log of another name is never touched' {
    ($kept -join ',') -eq 'LastTest-20261111-043500-filter.log,LastTest-20261111-053500-filter.log,LastTest-20261111-063500-filter.log,LastTest-20261111-073500-filter.log' -and
    (Test-Path -LiteralPath $gate) -and (Test-Path -LiteralPath $last)
  }
  (Get-Item -LiteralPath $last).LastWriteTime = $t0.AddHours(9)
  $odd = Save-CTestLog -BuildDir $bd -Pass 'a pass/with:odd chars' -Started $t0.AddHours(9)
  Test-That "a pass's name is made safe for a file name" { (Split-Path -Leaf $odd) -eq 'LastTest-20261111-113500-a-pass-with-odd-chars.log' }

  # ---- the deal, cmake/EngineTestDeal.cmake in script mode
  if (-not $Cmake) {
    Test-That 'a cmake to run the deal with (-Cmake, or cmake on PATH)' { $false }
  } else {
    $fixture = Join-Path $scratch 'fixture-costs.txt'
    Write-Text $fixture $fixtureTable
    $d = Invoke-Deal $fixture 3
    Test-That 'the deal reads a fixture table, a row ending in a comment included' { $d.Code -eq 0 -and $d.Parts.Count -eq 3 }
    Test-That 'costed files longest first, each to the least-loaded part (the lowest of equals); then the rest by name round the parts' {
      ($d.Parts -join ' / ') -eq 'part|0|100|big.cpp,a_new.cpp / part|1|90|mid.cpp,small.cpp,x_new.cpp / part|2|70|mid2.cpp,tiny.cpp'
    }
    Test-That "another test's row costs nothing here" { -not ($d.Parts | Where-Object { $_ -match '\|5\d\d\d\|' }) }
    $empty = Join-Path $scratch 'empty-costs.txt'
    Write-Text $empty "# nothing measured yet`n"
    $d = Invoke-Deal $empty 3
    Test-That 'an empty table is the name-order deal, round the parts' {
      $d.Code -eq 0 -and ($d.Parts -join ' / ') -eq 'part|0|0|a_new.cpp,mid2.cpp,x_new.cpp / part|1|0|big.cpp,small.cpp / part|2|0|mid.cpp,tiny.cpp'
    }
    $d = Invoke-Deal (Join-Path $scratch 'no-such-table.txt') 2
    Test-That 'no table at all is the empty one' { $d.Code -eq 0 -and ($d.Parts -join ' / ') -eq 'part|0|0|a_new.cpp,mid.cpp,small.cpp,x_new.cpp / part|1|0|big.cpp,mid2.cpp,tiny.cpp' }
    $bad = Join-Path $scratch 'bad-costs.txt'
    Write-Text $bad "r big.cpp ten`n"
    $d = Invoke-Deal $bad 3
    # CMake wraps an error's text at word boundaries, where depends on the path's length (the
    # Linux container's /tmp wrapped inside the quote), so the words are compared, not the lines.
    Test-That 'a malformed row stops the configure, quoted' { $d.Code -ne 0 -and ($d.Out -replace '\s+', ' ').Contains("'r big.cpp ten' is not") }

    # ---- T399: eight parts. The fixture's seconds sum to 360, an eighth is 45, and long.cpp is
    # twice that, so no deal makes the parts even: it must stand alone and the rest be even.
    $eight = Join-Path $scratch 'eight-costs.txt'
    $eightRows = [ordered]@{ 'long.cpp' = 90; 'c1.cpp' = 40; 'c2.cpp' = 38; 'c3.cpp' = 36; 'c4.cpp' = 34; 'c5.cpp' = 32; 'c6.cpp' = 30; 'c7.cpp' = 28; 'c8.cpp' = 10; 'c9.cpp' = 9; 'c10.cpp' = 8; 'c11.cpp' = 5 }
    Write-Text $eight ((@($eightRows.Keys | ForEach-Object { "v $_ $($eightRows[$_])" }) -join "`n") + "`n")
    $d = Invoke-Deal $eight 8 'v' (@($eightRows.Keys) + @('u3.cpp', 'u1.cpp', 'u2.cpp'))
    Test-That 'eight parts: a file longer than an eighth of the whole is alone among the costed, the rest are even, the uncosted go round (T399)' {
      $d.Code -eq 0 -and ($d.Parts -join ' / ') -eq ('part|0|90|long.cpp,u1.cpp / part|1|40|c1.cpp,u2.cpp / part|2|38|c2.cpp,u3.cpp / part|3|36|c3.cpp / ' +
        'part|4|39|c4.cpp,c11.cpp / part|5|40|c5.cpp,c10.cpp / part|6|39|c6.cpp,c9.cpp / part|7|38|c7.cpp,c8.cpp')
    } { $d.Parts -join ' / ' }

    # engine_view as this tree declares it, by this tree's own table. The seconds move at every gate,
    # so nothing here names one: what holds for any table is that every test file is in exactly one
    # part, that no part is without a measured file, and the deal's own bound on its longest part (an
    # even share plus the longest file).
    $viewLists = [IO.File]::ReadAllText((Join-Path $repo 'apps/engine_view/CMakeLists.txt'))
    $declared = [regex]::Match($viewLists, '(?m)^\s*E2E_TESTS \$\{_view_tests\} E2E_PARTS ([0-9]+)\)')
    Test-That 'engine_view''s end-to-end tests are declared in eight parts (T399)' { $declared.Success -and [int]$declared.Groups[1].Value -eq 8 } { "'$($declared.Value.Trim())'" }
    $viewFiles = @(Get-ChildItem -LiteralPath (Join-Path $repo 'apps/engine_view/tests') -Filter '*.cpp' -File | ForEach-Object Name | Sort-Object)
    $d = Invoke-Deal (Join-Path $repo 'cmake/test-costs.txt') 8 'engine_view' $viewFiles
    $dealt = @($d.Parts | ForEach-Object { ($_ -split '\|', 4)[3] -split ',' } | Where-Object { $_ })
    $loads = @($d.Parts | ForEach-Object { [int]($_ -split '\|')[2] })
    Test-That 'by the committed table every engine_view test file is in exactly one of the eight (T399)' {
      $d.Code -eq 0 -and $d.Parts.Count -eq 8 -and $viewFiles.Count -gt 8 -and (@($dealt | Sort-Object) -join ',') -eq ($viewFiles -join ',')
    } { $d.Out }
    $longest = [int](@([IO.File]::ReadAllLines((Join-Path $repo 'cmake/test-costs.txt')) | Where-Object { $_ -match '^engine_view\s+\S+\.cpp\s+([0-9]+)' } |
          ForEach-Object { [int]([regex]::Match($_, '^engine_view\s+\S+\s+([0-9]+)').Groups[1].Value) }) | Measure-Object -Maximum).Maximum
    Test-That 'and none is without a measured file, nor longer than an even share and the longest file (T399)' {
      $loads.Count -eq 8 -and $loads -notcontains 0 -and
        ($loads | Measure-Object -Maximum).Maximum -le ($loads | Measure-Object -Sum).Sum / 8 + $longest
    } { "loads $($loads -join ' '), longest file $longest" }

    # ---- -Predict, over a CTestTestfile.cmake as the configure writes one (the deal of the empty
    # table above) and the fixture table
    $build = Join-Path $scratch 'build'
    New-Item -ItemType Directory -Force -Path $build | Out-Null
    $filter = { param([string[]]$names) ($names | ForEach-Object { "*/$_,*\$_" }) -join ',' }
    Write-Text (Join-Path $build 'CTestTestfile.cmake') (@(
        "add_test([=[r.1]=] `"x`" `"--duration=true`" [=[--source-file=$(& $filter @('a_new.cpp', 'mid2.cpp', 'x_new.cpp'))]=])",
        "add_test([=[r.2]=] `"x`" `"--duration=true`" [=[--source-file=$(& $filter @('big.cpp', 'small.cpp'))]=])",
        "add_test([=[r.3]=] `"x`" `"--duration=true`" [=[--source-file=$(& $filter @('mid.cpp', 'tiny.cpp'))]=])",
        "add_test([=[flora]=] `"y`" `"--duration=true`")"
      ) -join "`n")
    $r = Invoke-Tool @('-Predict', '-BuildDir', $build, '-Table', $fixture, '-Cmake', $Cmake)
    $line = (($r.Out -split "`n") | Where-Object { $_ -like 'r: *' } | Select-Object -First 1) -replace '\s+', ' '
    Test-That '-Predict: each part as dealt now and as the table would deal it, with the files the table does not name' {
      $r.Code -eq 0 -and $line.Trim() -eq "r: 7 files, 2 not in the table (0 s); parts' seconds now: 60 130 70 (largest 130); by the table: 100 90 70 (largest 100)"
    }
    Test-That '-Predict reads only parted tests' { -not ($r.Out -match '(?m)^flora') }
    # The same file as CMake writes it from 4.4 (roadmap T385): a name quoted, an argument with a
    # backslash in two brackets.
    $asQuoted = { param([string]$text) ($text -replace '\[=\[([A-Za-z0-9_.]+)\]=\]', '"$1"') -replace '\[=\[(--source-file=[^\]]*)\]=\]', '[[$1]]' }
    $quotedBuild = Join-Path $scratch 'build-quoted'
    New-Item -ItemType Directory -Force -Path $quotedBuild | Out-Null
    Write-Text (Join-Path $quotedBuild 'CTestTestfile.cmake') (& $asQuoted ([IO.File]::ReadAllText((Join-Path $build 'CTestTestfile.cmake'))))
    $rq = Invoke-Tool @('-Predict', '-BuildDir', $quotedBuild, '-Table', $fixture, '-Cmake', $Cmake)
    Test-That '-Predict reads the same parts from a file whose names are quoted, as CMake 4.4 and later write them (T385)' {
      $rq.Code -eq 0 -and [IO.File]::ReadAllText((Join-Path $quotedBuild 'CTestTestfile.cmake')).Contains('add_test("r.1" "x" "--duration=true" [[--source-file=') -and
      ((($rq.Out -split "`n") | Where-Object { $_ -like 'r: *' } | Select-Object -First 1) -replace '\s+', ' ').Trim() -eq $line.Trim() -and -not ($rq.Out -match '(?m)^flora')
    }
    $r = Invoke-Tool @('-Predict', '-BuildDir', (Join-Path $scratch 'nowhere'), '-Table', $fixture, '-Cmake', $Cmake)
    Test-That '-Predict with no build directory is refused with 1' { $r.Code -eq 1 }

    # ---- T250: the configure's refusal of a part past the work a part has, run by -Predict -Budget
    $r = Invoke-Tool @('-Predict', '-BuildDir', $build, '-Table', $fixture, '-Cmake', $Cmake, '-Budget', '100')
    Test-That '-Predict -Budget: every part within it is exit 0 and says nothing over' { $r.Code -eq 0 -and -not $r.Out.Contains('OVER') }
    $r = Invoke-Tool @('-Predict', '-BuildDir', $build, '-Table', $fixture, '-Cmake', $Cmake, '-Budget', '99')
    Test-That '-Predict -Budget: a part past it is exit 3, and when one file alone is past it no count fits' {
      $r.Code -eq 3 -and ($r.Out -replace '\s+', ' ').Contains('OVER r.1 is 100 s by the cost table, past the 99 s of work a part has; no count of parts fits it, since big.cpp alone is 100 s')
    }
    $spread = Join-Path $scratch 'spread-costs.txt'
    Write-Text $spread "r big.cpp 50`nr mid.cpp 45`nr mid2.cpp 45`nr small.cpp 40`nr tiny.cpp 30`n"
    $r = Invoke-Tool @('-Predict', '-BuildDir', $build, '-Table', $spread, '-Cmake', $Cmake, '-Budget', '60')
    Test-That '-Predict -Budget: a part past it names the smallest count of parts whose deal fits (50, 85, 75 by three; five fit)' {
      $r.Code -eq 3 -and ($r.Out -replace '\s+', ' ').Contains('OVER r.2 is 85 s by the cost table, past the 60 s of work a part has; PARTS 5 fits it (its largest part 50 s)')
    }
    $e2eBuild = Join-Path $scratch 'build-e2e'
    New-Item -ItemType Directory -Force -Path $e2eBuild | Out-Null
    Write-Text (Join-Path $e2eBuild 'CTestTestfile.cmake') (([IO.File]::ReadAllText((Join-Path $build 'CTestTestfile.cmake'))) + "`nset_tests_properties([=[r.1]=] PROPERTIES  LABELS `"unit;e2e;r`" TIMEOUT `"600`")`n")
    $r = Invoke-Tool @('-Predict', '-BuildDir', $e2eBuild, '-Table', $spread, '-Cmake', $Cmake, '-Budget', '60')
    Test-That '-Predict -Budget: an end-to-end test is said and not held to it, as the configure holds it' {
      $r.Code -eq 0 -and $r.Out.Contains("r: an end-to-end test, its children's waits in its seconds, not held to the budget")
    }
    Write-Text (Join-Path $quotedBuild 'CTestTestfile.cmake') (& $asQuoted ([IO.File]::ReadAllText((Join-Path $e2eBuild 'CTestTestfile.cmake'))))
    $rq = Invoke-Tool @('-Predict', '-BuildDir', $quotedBuild, '-Table', $spread, '-Cmake', $Cmake, '-Budget', '60')
    Test-That '-Predict -Budget: and the same of a file whose names are quoted (T385)' {
      $rq.Code -eq 0 -and $rq.Out.Contains("r: an end-to-end test, its children's waits in its seconds, not held to the budget")
    }

    # ---- T283: the configure itself calls the refusal. A scratch tree with no language and no
    # driver, its parted test registered as engine_module_tests registers one (the deferred
    # _engine_test_parts of cmake/EngineModule.cmake), over a table that puts a part past 600 s.
    $cfg = {
      param([int]$parts, [string]$labels)
      $src = Join-Path $scratch "configure-$([guid]::NewGuid().ToString('N'))"
      New-Item -ItemType Directory -Force -Path $src | Out-Null
      foreach ($f in 'a_tests.cpp', 'b_tests.cpp', 'c_tests.cpp') { Write-Text (Join-Path $src $f) '' }
      Write-Text (Join-Path $src 'costs.txt') "r a_tests.cpp 400`nr b_tests.cpp 350`nr c_tests.cpp 300`n"
      $r = $repo -replace '\\', '/'
      Write-Text (Join-Path $src 'CMakeLists.txt') (@(
          'cmake_minimum_required(VERSION 3.25)', 'project(t283 NONE)', 'enable_testing()',
          "include(`"$r/cmake/EngineTestDeal.cmake`")", "include(`"$r/cmake/EngineModule.cmake`")",
          'set(ENGINE_TEST_WORK_TIMEOUT_S 600)', "engine_read_test_costs(`"$(($src -replace '\\', '/'))/costs.txt`")",
          'add_custom_target(engine_r_tests SOURCES a_tests.cpp b_tests.cpp c_tests.cpp)',
          "_engine_defer_test_parts(r engine_r_tests $parts `"$labels`" OFF `"`")"
        ) -join "`n")
      # The refusal is three wrapped lines on stderr and the configure's last line is on stdout.
      # A merged 2>&1 keeps no order between the two streams, so that line can land among the
      # three (T326: one check of 62, once, in a loaded container); stderr is read on its own.
      $errFile = Join-Path $src 'stderr.txt'
      $std = @(& $Cmake -S $src -B (Join-Path $src 'build') 2> $errFile | ForEach-Object { "$_" })
      $code = $LASTEXITCODE
      $err = if (Test-Path -LiteralPath $errFile) { [IO.File]::ReadAllText($errFile) } else { '' }
      $tf = Join-Path $src 'build/CTestTestfile.cmake'
      [pscustomobject]@{ Code = $code; Out = ($err -replace '\s+', ' ').Trim(); Std = (($std -join ' ') -replace '\s+', ' '); Tests = $(if (Test-Path -LiteralPath $tf) { [IO.File]::ReadAllText($tf) } else { '' }) }
    }
    $saw = { param($c) "exit $($c.Code); stderr: $($c.Out); stdout: $($c.Std)" }
    $over = & $cfg 2 'unit;r'
    Test-That 'a configure whose table puts a part past the work a part has stops, naming the part, the count that fits and the remedy (T283)' {
      $over.Code -ne 0 -and $over.Out.Contains('r.2 is 650 s by the cost table, past the 600 s of work a part has; PARTS 3 fits it (its largest part 400 s): raise its PARTS, or refresh cmake/test-costs.txt if the table is stale')
    } { & $saw $over }
    # A test's name in the file the configure wrote: in brackets from CMake up to 4.3, quoted
    # from 4.4 (roadmap T385; the hosted Windows image's CMake failed the two checks below by
    # the spelling alone).
    $registers = { param([string]$text, [string]$name) $text.Contains("add_test([=[$name]=] ") -or $text.Contains("add_test(`"$name`" ") }
    $fits = & $cfg 3 'unit;r'
    Test-That 'the same tree at the count it names configures, a part a file (T283)' {
      $fits.Code -eq 0 -and (& $registers $fits.Tests 'r.1') -and (& $registers $fits.Tests 'r.3') -and -not (& $registers $fits.Tests 'r.4')
    } { & $saw $fits }
    $e2eOver = & $cfg 2 'e2e;r'
    Test-That 'an end-to-end test''s parts over it configure, as the refusal leaves them (T283)' { $e2eOver.Code -eq 0 -and (& $registers $e2eOver.Tests 'r.2') } { & $saw $e2eOver }

    # ---- the GPU chains' deal (engine_deal_gpu_chains, roadmap T89): items with seconds and one
    # without, a group named for its lock among them
    $chains = {
      param([int]$n, [string[]]$items)
      $probe = Join-Path $scratch "chains-$([guid]::NewGuid().ToString('N')).cmake"
      Write-Text $probe (@(
          "include(`"$(($repo -replace '\\', '/'))/cmake/EngineTestDeal.cmake`")",
          "engine_deal_gpu_chains($n `"$($items -join ';')`" c)",
          "foreach(k RANGE 0 $($n - 1))",
          '  string(JOIN "," f ${c_${k}})',
          '  message(STATUS "chain|${k}|${c_load_${k}}|${f}")',
          'endforeach()'
        ) -join "`n")
      $out = @(& $Cmake -P $probe 2>&1 | ForEach-Object { "$_" })
      [pscustomobject]@{ Code = $LASTEXITCODE; Chains = @($out | Where-Object { $_ -like '-- chain|*' } | ForEach-Object { $_.Substring(3) }) }
    }
    $items = @('rocks=330', '@e2e_apps=1600', 'water=120', 'new_test', 'renderer.1=400', 'renderer.3=390')
    $c = & $chains 2 $items
    Test-That 'two chains: longest first, each to the chain with the least so far, the unmeasured after them round the chains' {
      $c.Code -eq 0 -and ($c.Chains -join ' / ') -eq 'chain|0|1600|@e2e_apps,new_test / chain|1|1240|renderer.1,renderer.3,rocks,water'
    }
    $c = & $chains 1 $items
    Test-That 'one chain holds every item, as the single gpu_device lock did' {
      $c.Code -eq 0 -and ($c.Chains -join ' / ') -eq 'chain|0|2840|@e2e_apps,renderer.1,renderer.3,rocks,water,new_test'
    }

    # ---- the order a chain's tests start in, as their COSTs (engine_order_gpu_chain, roadmap T398)
    $order = {
      param([string[]]$tests)
      $probe = Join-Path $scratch "order-$([guid]::NewGuid().ToString('N')).cmake"
      Write-Text $probe (@(
          "include(`"$(($repo -replace '\\', '/'))/cmake/EngineTestDeal.cmake`")",
          "engine_order_gpu_chain(`"$($tests -join ';')`" 100000 o)",
          'string(JOIN "," o ${o})',
          'message(STATUS "order|${o}")'
        ) -join "`n")
      $out = @(& $Cmake -P $probe 2>&1 | ForEach-Object { "$_" })
      [pscustomobject]@{ Code = $LASTEXITCODE; Order = (@($out | Where-Object { $_ -like '-- order|*' } | ForEach-Object { $_.Substring(9) }) -join ' '); Out = ($out -join ' ') }
    }
    $o = & $order @('rocks=330', 'new_b', 'water=120', 'renderer.1=400', 'renderer.3=390', 'new_a')
    Test-That "a chain's tests cost the floor and the chain's seconds still to run, longest first, an unmeasured one last and one second (T398)" {
      $o.Code -eq 0 -and $o.Order -eq 'renderer.1=101242,renderer.3=100842,rocks=100452,water=100122,new_a=100002,new_b=100001'
    } { "exit $($o.Code); $($o.Out)" }
    $o = & $order @('b=50', 'a=50')
    Test-That 'two tests of one cost go by name, and no two costs are equal (T398)' { $o.Code -eq 0 -and $o.Order -eq 'a=100100,b=100050' } { "exit $($o.Code); $($o.Out)" }
    $o = & $order @()
    Test-That 'a chain with no test has no order (T398)' { $o.Code -eq 0 -and $o.Order -eq '' -and $o.Out.Contains('order|') } { "exit $($o.Code); $($o.Out)" }

    # ---- build.chain_order's refusals (cmake/CheckChainOrder.cmake, roadmap T398), over
    # CTestTestfile.cmake files as the configure writes them, the last test's in a subdirectory. The
    # registered test reads the real tree's.
    $orderTable = Join-Path $scratch 'order-costs.txt'
    Write-Text $orderTable "rocks * 330`nwater * 120`nlate * 50`n"
    $listed = {
      param([string]$name, [int]$cost, [int]$timeout, [string[]]$labels, [string[]]$locks)
      $p = 'ENVIRONMENT "ENGINE_TEST_DEVICES=report"'
      if ($cost) { $p = "COST `"$cost`" $p" }
      $p += " LABELS `"$($labels -join ';')`""
      if ($locks) { $p += " RESOURCE_LOCK `"$($locks -join ';')`"" }
      $p += " TIMEOUT `"$timeout`" _BACKTRACE_TRIPLES `"C:/w/CMakeLists.txt;1;add_test;C:/w/CMakeLists.txt;0;`""
      "add_test([=[$name]=] `"x`" `"--duration=true`" [=[--source-file=*/a.cpp,*\a.cpp]=])`nset_tests_properties([=[$name]=] PROPERTIES  $p)"
    }
    # $included: the text of a script the subdirectory's file includes after its test.
    # $noDriver: ENGINE_TEST_NO_DRIVER's value.
    $checkOrder = {
      param([string[]]$tests, [string]$driverFiles, [string]$included, [string]$noDriver)
      $tree = Join-Path $scratch "tree-$([guid]::NewGuid().ToString('N'))"
      New-Item -ItemType Directory -Force -Path (Join-Path $tree 'sub') | Out-Null
      $at = $tree -replace '\\', '/'
      $last = $tests.Count - 1
      Write-Text (Join-Path $tree 'CTestTestfile.cmake') ((@($tests | Select-Object -First $last) + 'subdirs("no_such_directory")' + 'subdirs("sub")') -join "`n")
      $sub = @($tests[$last])
      if ($included) { Write-Text (Join-Path $tree 'given.cmake') $included; $sub += "include(`"$at/given.cmake`")" }
      Write-Text (Join-Path $tree 'sub/CTestTestfile.cmake') ($sub -join "`n")
      # Both variables are set or removed for the child alone, whatever form this run itself has.
      $set = @(
        $(if ($driverFiles) { "VK_DRIVER_FILES=$driverFiles" } else { '--unset=VK_DRIVER_FILES' }),
        $(if ($noDriver) { "ENGINE_TEST_NO_DRIVER=$noDriver" } else { '--unset=ENGINE_TEST_NO_DRIVER' }))
      $out = @(& $Cmake -E env @set $Cmake "-DBUILD_DIR=$at" "-DTABLE=$($orderTable -replace '\\', '/')" '-DFLOOR=100000' -P "$repo/cmake/CheckChainOrder.cmake" 2>&1 | ForEach-Object { "$_" })
      [pscustomobject]@{ Code = $LASTEXITCODE; Out = (($out -join ' ') -replace '\s+', ' '); Tree = $tree }
    }
    $sawOrder = { param($c) "exit $($c.Code); $($c.Out)" }
    $outside = @((& $listed 'gpu_lock' 0 1500 @('unit', 'gpu_lock')), (& $listed 'tools.long' 0 3000 @('tools')))
    $one = @(
      (& $listed 'water' 100120 2400 @('unit', 'gpu', 'water') @('gpu_device.1')),
      (& $listed 'renderer.1' 100850 2400 @('unit', 'gpu') @('gpu_device.1')),
      (& $listed 'rocks' 100450 2400 @('e2e', 'gpu', 'desktop') @('e2e_apps', 'gpu_device.1')))
    $two = @((& $listed 'late' 100050 2400 @('gpu') @('gpu_device.2')))
    $c = & $checkOrder ($outside + $one + $two)
    Test-That 'build.chain_order passes a tree whose chains cost more than any test outside them can, in the order of their remaining seconds (T398)' {
      $c.Code -eq 0 -and $c.Out.Contains('gpu_device.1 3 tests from renderer.1 at 100850, gpu_device.2 1 tests from late at 100050') -and $c.Out.Contains('of the 2 tests outside them is 3000')
    } { & $sawOrder $c }
    Test-That 'and starts no ctest in that tree, which would open its run''s log again (T398)' { $c.Code -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $c.Tree 'Testing')) } { & $sawOrder $c }
    $c = & $checkOrder ($outside + $one + (& $listed 'late' 0 2400 @('gpu'))) '' 'set_tests_properties(late no_such_test PROPERTIES COST 100050 RESOURCE_LOCK "gpu_device.2")'
    Test-That 'and reads a lock given by a script the CTest files include, as CTest does (T398)' { $c.Code -eq 0 -and $c.Out.Contains('gpu_device.2 1 tests from late at 100050') } { & $sawOrder $c }
    $c = & $checkOrder ($outside + $one + (& $listed 'late' 0 2400 @('gpu') @('gpu_device.2')))
    Test-That 'and refuses a test in a chain with no COST, naming it (T398)' { $c.Code -ne 0 -and $c.Out.Contains('in a chain with no COST: late') } { & $sawOrder $c }
    $c = & $checkOrder ($outside + $one + $two + (& $listed 'dear' 200000 1500 @('unit')))
    Test-That 'and a test outside the chains with a COST as high as theirs (T398)' { $c.Code -ne 0 -and $c.Out.Contains("dear is in no chain and its COST 200000 is not under the chains' lowest COST 100050") } { & $sawOrder $c }
    $c = & $checkOrder ($outside + $one + $two + (& $listed 'endless' 0 100050 @('unit')))
    Test-That 'and one whose TIMEOUT would let its measured seconds reach theirs (T398)' { $c.Code -ne 0 -and $c.Out.Contains("endless is in no chain and its TIMEOUT 100050 is not under the chains' lowest COST 100050") } { & $sawOrder $c }
    $c = & $checkOrder ($outside + (& $listed 'water' 100450 2400 @('gpu') @('gpu_device.1')) + (& $listed 'rocks' 100330 2400 @('gpu') @('gpu_device.1')))
    Test-That 'and a chain that starts a shorter test before a longer one (T398)' { $c.Code -ne 0 -and $c.Out.Contains('gpu_device.1: rocks (330 s) is placed after water (120 s)') } { & $sawOrder $c }
    $c = & $checkOrder ($outside + (& $listed 'rocks' 100331 2400 @('gpu') @('gpu_device.1')))
    Test-That "and a test placed by other seconds than its row in the cost table (T398)" { $c.Code -ne 0 -and $c.Out.Contains('rocks is placed by 331 s and its row in the cost table says 330') } { & $sawOrder $c }
    $c = & $checkOrder ($outside + (& $listed 'x.1' 100090 2400 @('gpu') @('gpu_device.1')) + (& $listed 'x.2' 100090 2400 @('gpu') @('gpu_device.1')))
    Test-That 'and two tests of one chain at one cost (T398)' { $c.Code -ne 0 -and $c.Out.Contains('COST 100090 is not above 100090, what follows it') } { & $sawOrder $c }
    $noChain = $outside + (& $listed 'late' 0 2400 @('gpu'))
    $c = & $checkOrder $noChain
    Test-That 'and a tree whose gpu-labelled tests hold no chain at all (T398)' { $c.Code -ne 0 -and $c.Out.Contains('labelled gpu and in no chain: late') } { & $sawOrder $c }
    # The no-driver form's three marks (T394): together they excuse it, and each one missing does not.
    $formFile = Join-Path $scratch 'no-vulkan-driver.json'
    $c = & $checkOrder $noChain $formFile '' '1'
    Test-That 'but not in the no-driver run that asks to do without its chains (T394, T398)' { $c.Code -eq 0 -and $c.Out.Contains('this run has no driver and its tests no chain') } { & $sawOrder $c }
    $presentFile = Join-Path $scratch 'present/no-vulkan-driver.json'
    New-Item -ItemType Directory -Force -Path (Split-Path $presentFile) | Out-Null
    Write-Text $presentFile '{}'
    $short = [ordered]@{
      'ENGINE_TEST_NO_DRIVER is not set, as in the gate''s driverless pass' = @($formFile, '')
      'ENGINE_TEST_NO_DRIVER is 0'                                          = @($formFile, '0')
      'VK_DRIVER_FILES is not set'                                          = @('', '1')
      'VK_DRIVER_FILES names another missing file'                          = @((Join-Path $scratch 'no-such-driver.json'), '1')
      'the file VK_DRIVER_FILES names exists'                               = @($presentFile, '1')
    }
    foreach ($why in $short.Keys) {
      $c = & $checkOrder $noChain $short[$why][0] '' $short[$why][1]
      Test-That "and refuses it still where $why (T394, T398)" { $c.Code -ne 0 -and $c.Out.Contains('labelled gpu and in no chain: late') } { & $sawOrder $c }
    }
    $c = & $checkOrder $outside
    Test-That 'and a tree with no gpu-labelled test has nothing to hold (T398)' { $c.Code -eq 0 -and $c.Out.Contains('is labelled gpu, so it has no chain to order') } { & $sawOrder $c }

    # ---- build.test_timeouts' refusals (cmake/CheckTestTimeouts.cmake, roadmap T324, T403), over the
    # trees the order's cases write: the last test given is the subdirectory's. $registered: how many
    # tests the configure says it registered, ENGINE_TEST_REGISTERED's value.
    $checkTimeouts = {
      param([string[]]$tests, [string]$registered)
      $tree = (& $checkOrder $tests).Tree
      $set = if ($registered) { "ENGINE_TEST_REGISTERED=$registered" } else { '--unset=ENGINE_TEST_REGISTERED' }
      $out = @(& $Cmake -E env $set $Cmake "-DBUILD_DIR=$($tree -replace '\\', '/')" -P "$repo/cmake/CheckTestTimeouts.cmake" 2>&1 | ForEach-Object { "$_" })
      [pscustomobject]@{ Code = $LASTEXITCODE; Out = (($out -join ' ') -replace '\s+', ' '); Tree = $tree }
    }
    $bare = { param([string]$name) (& $listed $name 0 1500 @('unit')) -replace ' TIMEOUT "\d+"', '' }
    $c = & $checkTimeouts ($outside + (& $listed 'quick' 0 30 @('unit')))
    Test-That 'build.test_timeouts passes a tree whose every test has a TIMEOUT, counting them, and starts no ctest there (T403)' {
      $c.Code -eq 0 -and $c.Out.Contains('3 of 3 tests have a TIMEOUT; the shortest 30 s (quick), the longest 3000 s (tools.long)') -and -not (Test-Path -LiteralPath (Join-Path $c.Tree 'Testing'))
    } { & $sawOrder $c }
    $c = & $checkTimeouts ($outside + (& $bare 'late'))
    Test-That 'and refuses a test in a subdirectory with no TIMEOUT, naming it (T403)' { $c.Code -ne 0 -and $c.Out.Contains('1 of 3 tests') -and $c.Out.Contains('in the CTest files: late.') } { & $sawOrder $c }
    $c = & $checkTimeouts (@(& $listed 'zero' 0 0 @('unit')) + $outside)
    Test-That 'and one whose TIMEOUT is 0 (T403)' { $c.Code -ne 0 -and $c.Out.Contains('in the CTest files: zero.') } { & $sawOrder $c }
    $c = & $checkTimeouts ($outside + (& $listed 'twin' 0 1500 @('unit')) + (& $bare 'twin'))
    Test-That 'and the second of two tests of one name, which CTest runs as its own (T403)' { $c.Code -ne 0 -and $c.Out.Contains('1 of 4 tests') -and $c.Out.Contains('in the CTest files: twin (2).') } { & $sawOrder $c }
    # The count the finalize gives both checks, in the reader they share.
    $three = $outside + (& $listed 'quick' 0 30 @('unit'))
    $c = & $checkTimeouts $three '4'
    Test-That 'and a tree whose files show fewer tests than the configure registered (T403)' { $c.Code -ne 0 -and $c.Out.Contains('add 3 tests and the configure registered 4') } { & $sawOrder $c }
    $same = & $checkTimeouts $three '3'
    $more = & $checkTimeouts $three '2'
    Test-That 'but not one that shows as many, or one a deferred call added (T403)' { $same.Code -eq 0 -and $more.Code -eq 0 -and $more.Out.Contains('3 of 3 tests have a TIMEOUT') } { "$(& $sawOrder $same) / $(& $sawOrder $more)" }
  }

  # ---- -Whole: a whole test's seconds (roadmap T89)
  Write-Text $table $seed
  $r = Invoke-Tool @('-Whole', '-Log', $serverLog, '-Tests', 'flora,renderer.2,water', '-Out', $table)
  $rows = @([IO.File]::ReadAllLines($table))
  Test-That "-Whole writes '<test> * <seconds>' from Test time, labelled, and keeps the other rows" {
    $r.Code -eq 0 -and $rows -contains 'flora * 99  # linux-server' -and $rows -contains 'gfx raster_tests.cpp 30  # linux-server' -and $rows[0] -eq "# the table's comment"
  }
  Test-That "-Whole takes the process's printed lock wait off, and never writes less than 1" { $rows -contains 'renderer.2 * 1  # linux-server' }
  Test-That '-Whole names a test no log ran' { $r.Out.Contains('1 not in any log (water)') }
  $again = Join-Path $scratch 'whole-build'
  New-Item -ItemType Directory -Force -Path $again | Out-Null
  Write-Text (Join-Path $again 'CTestTestfile.cmake') (@(
      'add_test([=[renderer.2]=] "x" "--duration=true" [=[--source-file=*/b_tests.cpp,*\b_tests.cpp]=])',
      'set_tests_properties([=[renderer.2]=] PROPERTIES  LABELS "unit;gpu" TIMEOUT "2400")',
      'add_test([=[flora]=] "y" "--duration=true")',
      'set_tests_properties([=[flora]=] PROPERTIES  LABELS "unit;gpu" TIMEOUT "2400")',
      'add_test([=[lint]=] "z")',
      'set_tests_properties([=[lint]=] PROPERTIES  LABELS "lint")'
    ) -join "`n")
  Write-Text $table $seed
  $r = Invoke-Tool @('-Whole', '-Log', $serverLog, '-BuildDir', $again, '-Out', $table)
  $rows = @([IO.File]::ReadAllLines($table) | Where-Object { $_ -match ' \* ' })
  Test-That "-Whole with -BuildDir: every test labelled gpu that is not a part, and nothing else" { $r.Code -eq 0 -and ($rows -join '|') -eq 'flora * 99  # linux-server' }
  # The same build's file as CMake writes it from 4.4 (roadmap T385): names quoted.
  $againText = [IO.File]::ReadAllText((Join-Path $again 'CTestTestfile.cmake'))
  Write-Text (Join-Path $again 'CTestTestfile.cmake') (($againText -replace '\[=\[([A-Za-z0-9_.]+)\]=\]', '"$1"') -replace '\[=\[(--source-file=[^\]]*)\]=\]', '[[$1]]')
  Write-Text $table $seed
  $r = Invoke-Tool @('-Whole', '-Log', $serverLog, '-BuildDir', $again, '-Out', $table)
  $rows = @([IO.File]::ReadAllLines($table) | Where-Object { $_ -match ' \* ' })
  Test-That "-Whole with -BuildDir reads the same from a file whose names are quoted (T385)" {
    $r.Code -eq 0 -and ($rows -join '|') -eq 'flora * 99  # linux-server' -and [IO.File]::ReadAllText((Join-Path $again 'CTestTestfile.cmake')).Contains('set_tests_properties("flora" PROPERTIES')
  }
  $r = Invoke-Tool @('-Whole', '-Log', $serverLog, '-Out', $table)
  Test-That '-Whole with neither -Tests nor -BuildDir is usage, 2' { $r.Code -eq 2 }

  # ---- -NoDevice: the labels a gate's logs say are no longer needed (T170's report)
  $report = 'engine-test: labelled gpu and opened no device: nothing in this test''s tree called gfx::Device::create (docs/ci/what-to-run.md, "Tests that open no device")'
  function New-RunText([string]$name, [bool]$reported, [string]$verdict = 'Passed') {
    $out = if ($reported) { $report } else { '0.100000 s: a case' }
    return "1/9 Testing: $name`n1/9 Test: $name`nCommand: `"x.exe`"`nOutput:`n----------------------------------------------------------`n$out`n<end of output>`nTest time =   1.00 sec`n----------------------------------------------------------`nTest $verdict.`n`"$name`" end time: Nov 17 01:00`n"
  }
  $gateA = Join-Path $scratch 'LastTest-gate-a.log'
  $gateB = Join-Path $scratch 'LastTest-gate-b.log'
  Write-Text $gateA ((New-RunText 'rocks' $true) + (New-RunText 'parted.1' $true) + (New-RunText 'parted.2' $true) +
                     (New-RunText 'mixed' $true) + (New-RunText 'quiet' $false) + (New-RunText 'failed' $false 'Failed'))
  Write-Text $gateB ((New-RunText 'rocks' $true) + (New-RunText 'parted.1' $true) + (New-RunText 'mixed' $false))
  $r = Invoke-Tool @('-NoDevice', '-Log', "$gateA,$gateB")
  $lines = @($r.Out -split "`r?`n" | Where-Object { $_ -match '\S' })
  Test-That '-NoDevice: a test every passing run of which reported is a label that can come off, in both logs' {
    $r.Code -eq 0 -and ($lines -contains 'rocks  opened no device in 2 of 2 passing run(s)  [gate-a, gate-b]  label can come off')
  }
  Test-That '-NoDevice: a parted test counts its parts as one test' {
    $lines -contains 'parted  opened no device in 3 of 3 passing run(s)  [gate-a, gate-b]  label can come off'
  }
  Test-That '-NoDevice: a test that reported in one run and opened a device in another is mixed' {
    $lines -contains 'mixed  opened no device in 1 of 2 passing run(s)  [gate-a]  mixed'
  }
  Test-That '-NoDevice: a test that never reported, and a failed run, are not in the answer' {
    -not ($r.Out -match '(?m)^(quiet|failed) ') -and $lines.Count -eq 3
  }
  $r = Invoke-Tool @('-NoDevice', '-Log', $gateA, '-Tests', 'quiet')
  Test-That '-NoDevice: -Tests limits it, and nothing to report says so with exit 0' { $r.Code -eq 0 -and $r.Out.Contains('no test in LastTest-gate-a.log reported opening no device') }
  $r = Invoke-Tool @('-NoDevice')
  Test-That '-NoDevice with no log is usage, 2' { $r.Code -eq 2 }
  $r = Invoke-Tool @('-NoDevice', '-Log', (Join-Path $scratch 'missing.log'))
  Test-That '-NoDevice with a missing log is refused, 1' { $r.Code -eq 1 }
  Test-That 'no child was lost after the last check above' { $true }
} finally {
  if ($KeepTemp) { Write-Host "kept $scratch" } else { Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed:" -ForegroundColor Red
  foreach ($f in $failures) { Write-Host "  - $f" }
  exit 1
}
Write-Host "test-costs: $checks checks passed" -ForegroundColor Green
exit 0
