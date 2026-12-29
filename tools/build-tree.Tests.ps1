#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/lib/BuildTree.psm1 and the rule `tools/dev.ps1 build` and `test` keep with it.
  Runs under CTest as `tools.build_tree`.

.DESCRIPTION
  A build tree is configured when it has a CMakeCache.txt beside a build.ninja that holds a build
  statement (roadmap T320; docs/ci/what-to-run.md, "A tree that is configured and holds nothing to
  build"). Batch 87 found a slot's tree with a real cache beside a build.ninja of 2 bytes: dev.ps1
  took it as configured, ninja built nothing and exited 0, and an old test executable ran as the
  change's. So: the four states over trees written here, and then dev.ps1 itself, copied with its
  library into a scratch root and run against a stand-in `cmake` that records what it was asked
  and either writes a build.ninja or leaves the tree as it was. No real CMake, compiler, ninja or
  ctest runs, and nothing outside the scratch root is written.

  And what the same two commands write down (roadmap T401; docs/ci/run-records.md): the edge lines,
  the compiler cache's line and the test ledger, over tools/lib/RunRecord.psm1 and through the same
  copied dev.ps1, with a stand-in `ctest` and `ccache` beside the `cmake`. Here because this is the
  CTest test that runs dev.ps1 against stand-ins; and so is `test -Case` (roadmap T524;
  docs/ci/one-case.md), over tools/lib/TestCase.psm1 and logs written here in CTest's form.

      pwsh tools/build-tree.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/BuildTree.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/RunRecord.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/CompilerCache.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/TestCase.psm1') -Force

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

$isWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
$pwsh = (Get-Process -Id $PID).Path
$root = Join-Path ([IO.Path]::GetTempPath()) "engine-build-tree-$([guid]::NewGuid().ToString('N'))"
[void](New-Item -ItemType Directory -Force -Path $root)

# A tree in the scratch root: $cache writes a CMakeCache.txt, $ninja is build.ninja's text or $null
# for none, and $extra names further files of the tree with their text.
function New-Tree([string]$name, [bool]$cache, $ninja, [hashtable]$extra = @{}) {
  $dir = Join-Path $root "trees/$name"
  [void](New-Item -ItemType Directory -Force -Path $dir)
  if ($cache) { [IO.File]::WriteAllText((Join-Path $dir 'CMakeCache.txt'), "CMAKE_MAKE_PROGRAM:FILEPATH=ninja`n") }
  if ($null -ne $ninja) { [IO.File]::WriteAllText((Join-Path $dir 'build.ninja'), $ninja) }
  foreach ($k in $extra.Keys) { [IO.File]::WriteAllText((Join-Path $dir $k), $extra[$k]) }
  return $dir
}

$real = "# CMAKE generated file: DO NOT EDIT!`ninclude CMakeFiles/rules.ninja`n`nbuild all: phony lib.a`n"
$emptyish = "`r`n"   # the 2 bytes batch 87 found

try {
  # The states, over trees written here.
  $s = Get-BuildTreeState -BuildDir (New-Tree 'none' $false $null)
  Test-That 'no CMakeCache.txt is unconfigured, an ordinary first build' { -not $s.Configured -and $s.State -eq 'unconfigured' }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'ninja-only' $false $real)
  Test-That 'a build.ninja with no cache beside it is still unconfigured' { -not $s.Configured -and $s.State -eq 'unconfigured' }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'missing' $true $null)
  Test-That 'a cache with no build.ninja is ninja-missing, and says so' {
    -not $s.Configured -and $s.State -eq 'ninja-missing' -and $s.Reason -match 'build\.ninja is missing'
  }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'two-bytes' $true $emptyish)
  Test-That 'a cache beside a build.ninja of 2 bytes is ninja-empty, and the reason gives the size' {
    -not $s.Configured -and $s.State -eq 'ninja-empty' -and $s.Reason -match 'holds no build statement \(2 bytes\)'
  }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'zero-bytes' $true '')
  Test-That 'an empty build.ninja is ninja-empty' { -not $s.Configured -and $s.State -eq 'ninja-empty' -and $s.Reason -match '\(0 bytes\)' }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'no-statement' $true "# build all: phony`nrule build_x`n  command = x`ninclude CMakeFiles/rules.ninja`n")
  Test-That 'a comment, a rule named build_x and an include of nothing are not build statements' { $s.State -eq 'ninja-empty' }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'real' $true $real)
  Test-That 'a cache beside a build.ninja with a build statement is configured' { $s.Configured -and $s.State -eq 'configured' }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'sub' $true "subninja sub.ninja`n" @{ 'sub.ninja' = "build x: phony`n" })
  Test-That 'a build statement in a file build.ninja names by subninja counts' { $s.Configured }
  $s = Get-BuildTreeState -BuildDir (New-Tree 'loop' $true "include build.ninja`n")
  Test-That 'a build.ninja that includes itself ends, and is ninja-empty' { $s.State -eq 'ninja-empty' }

  # The path macros an error names (T395), over each compiler's message.
  $paths = "name|ENGINE_APP_PATH`nname|ENGINE_SOURCE_DIR`nreader|engine_a_tests|/tree/a.cpp|ENGINE_APP_PATH`n"
  $tree = New-Tree 'paths' $true $real @{ 'test_paths.txt' = $paths }
  $cl = "a.cpp(12): error C2065: 'ENGINE_SOURCE_DIR': undeclared identifier"
  Test-That 'an error naming a path macro is found, from cl, GCC and Clang' {
    (@(Find-MissingTestPath -Lines @('[1/2] x', $cl) -BuildDir $tree) -join ',') -eq 'ENGINE_SOURCE_DIR' -and
    (@(Find-MissingTestPath -Lines @("a.cpp:12:3: error: 'ENGINE_APP_PATH' was not declared in this scope") -BuildDir $tree) -join ',') -eq 'ENGINE_APP_PATH' -and
    (@(Find-MissingTestPath -Lines @("a.cpp:12:3: error: use of undeclared identifier 'ENGINE_APP_PATH'") -BuildDir $tree) -join ',') -eq 'ENGINE_APP_PATH'
  }
  Test-That 'the word a source that does not read one has for it is found as that macro' {
    (@(Find-MissingTestPath -Lines @("a.cpp(12): error C2065: 'ENGINE_APP_PATH_not_given_configure_again': undeclared identifier") -BuildDir $tree) -join ',') -eq 'ENGINE_APP_PATH'
  }
  Test-That 'a compile command that holds one, another identifier and a longer name are not' {
    @(Find-MissingTestPath -Lines @('cl -DENGINE_APP_PATH=ENGINE_APP_PATH_not_given_configure_again -Werror -c a.cpp', "a.cpp(3): error C2065: 'y': undeclared identifier",
        "a.cpp(3): error C2065: 'ENGINE_APP_PATHS': undeclared identifier", '') -BuildDir $tree).Count -eq 0
  }
  Test-That 'a tree with no list, and a build with no output, name none' {
    @(Find-MissingTestPath -Lines @($cl) -BuildDir (New-Tree 'no-paths' $true $real)).Count -eq 0 -and
    @(Find-MissingTestPath -Lines @() -BuildDir $tree).Count -eq 0
  }

  # dev.ps1 itself, copied with its library into a scratch root that is not a git checkout (so no
  # compiler or shader cache is decided), against a stand-in cmake first on PATH.
  $devRoot = Join-Path $root 'repo'
  [void](New-Item -ItemType Directory -Force -Path (Join-Path $devRoot 'tools'))
  Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'dev.ps1') -Destination (Join-Path $devRoot 'tools/dev.ps1')
  Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'lib') -Destination (Join-Path $devRoot 'tools/lib') -Recurse
  $stub = Join-Path $root 'stub'
  [void](New-Item -ItemType Directory -Force -Path $stub)
  $stubLog = Join-Path $root 'cmake-calls.txt'
  # The stand-in: one line per call; a configure (`--preset <name>`) writes a real build.ninja (and a
  # cache where there was none) when
  # STUB_CONFIGURE is 'mend' and leaves the tree alone when it is 'leave'; a build does nothing, or,
  # with STUB_BUILD_ERROR, prints that line and fails until a configure has run (with
  # STUB_BUILD_ALWAYS_FAILS as well, after one too), or, with STUB_BUILD_REFUSED, prints the lines of
  # that file and fails, the first STUB_BUILD_REFUSALS times.
  [IO.File]::WriteAllText((Join-Path $stub 'cmake.ps1'), @'
Add-Content -LiteralPath $env:STUB_CMAKE_LOG -Value ($args -join ' ')
if ($args[0] -eq '--build' -and $env:STUB_BUILD_REFUSED -and
    @(Select-String -LiteralPath $env:STUB_CMAKE_LOG -Pattern '^--build').Count -le [int]$env:STUB_BUILD_REFUSALS) {
  Get-Content -LiteralPath $env:STUB_BUILD_REFUSED
  exit 1
}
if ($args[0] -eq '--build' -and $env:STUB_BUILD_ERROR -and ($env:STUB_BUILD_ALWAYS_FAILS -or
    -not (Select-String -LiteralPath $env:STUB_CMAKE_LOG -Pattern '^--preset' -Quiet))) {
  Write-Output $env:STUB_BUILD_ERROR
  exit 1
}
if ($args[0] -eq '--preset' -and $env:STUB_CONFIGURE -eq 'mend') {
  $dir = Join-Path (Get-Location) "build/$($args[1])"
  [IO.File]::WriteAllText((Join-Path $dir 'build.ninja'), "build all: phony`n")
  $cache = Join-Path $dir 'CMakeCache.txt'
  if (-not (Test-Path -LiteralPath $cache)) { [IO.File]::WriteAllText($cache, "CMAKE_MAKE_PROGRAM:FILEPATH=ninja`n") }
}
# A build with the stand-in ccache: the machine's counters move, and the file CCACHE_STATSLOG names
# is made, as the first compile through a real one would make it. No counters are moved where there
# are none: on Windows this file is found before cmake.cmd and runs inside dev.ps1, whose
# $ErrorActionPreference would make a missing file the build's failure.
if ($args[0] -eq '--build' -and $env:STUB_CCACHE) {
  $after = Join-Path $env:STUB_CCACHE 'after.txt'
  if (Test-Path -LiteralPath $after) { Copy-Item -LiteralPath $after -Destination (Join-Path $env:STUB_CCACHE 'machine.txt') -Force }
  if ($env:CCACHE_STATSLOG) { [IO.File]::WriteAllText($env:CCACHE_STATSLOG, "# a.cpp`ndirect_cache_hit`n") }
}
if ($args[0] -eq '--build' -and $env:STUB_BUILD_EXIT) { exit ([int]$env:STUB_BUILD_EXIT) }
exit 0
'@)
  # The stand-in ctest prints a canned end of a run and exits as told; with STUB_CTEST_LOG it leaves
  # that file's text as the preset's LastTest.log, and with STUB_CTEST_ASKED it writes there what it
  # was given, the variable a named case goes by and then its arguments, a line each. The stand-in
  # ccache answers the three questions dev.ps1 asks one: its version, the machine's counters, a stats
  # log's counts.
  [IO.File]::WriteAllText((Join-Path $stub 'ctest.ps1'), @'
if ($env:STUB_CTEST_ASKED) { [IO.File]::WriteAllLines($env:STUB_CTEST_ASKED, [string[]](@("$env:ENGINE_TEST_CASE") + $args)) }
if ($env:STUB_CTEST_LOG) {
  $dir = Join-Path (Get-Location).ProviderPath "build/$($args[1])/Testing/Temporary"
  [void](New-Item -ItemType Directory -Force -Path $dir)
  [IO.File]::WriteAllText((Join-Path $dir 'LastTest.log'), [IO.File]::ReadAllText($env:STUB_CTEST_LOG))
}
if ($env:STUB_CTEST_OUT) { Get-Content -LiteralPath $env:STUB_CTEST_OUT }
exit ([int]"0$env:STUB_CTEST_EXIT")
'@)
  [IO.File]::WriteAllText((Join-Path $stub 'ccache.ps1'), @'
if ($args -contains '--version') { 'ccache version 4.13.1'; exit 0 }
if ($args -contains '--print-stats') { Get-Content -LiteralPath (Join-Path $env:STUB_CCACHE 'machine.txt'); exit 0 }
if ($args -contains '--print-log-stats' -and (Test-Path -LiteralPath "$env:CCACHE_STATSLOG")) { Get-Content -LiteralPath (Join-Path $env:STUB_CCACHE 'own.txt'); exit 0 }
exit 1
'@)
  foreach ($program in 'cmake', 'ctest', 'ccache') {
    if ($isWin) {
      [IO.File]::WriteAllText((Join-Path $stub "$program.cmd"), "@`"$pwsh`" -NoProfile -NonInteractive -File `"$stub\$program.ps1`" %*`r`n")
    } else {
      $sh = Join-Path $stub $program
      [IO.File]::WriteAllText($sh, "#!/bin/sh`nexec `"$pwsh`" -NoProfile -NonInteractive -File `"$stub/$program.ps1`" `"`$@`"`n")
      & chmod +x $sh
    }
  }
  $preset = 'stub-preset'
  $buildDir = Join-Path $devRoot "build/$preset"

  # One run of the copied dev.ps1: the tree set up as asked, its output, exit code and the calls, and
  # the ledger's lines. $buildError is the line a build fails with until the tree is configured, beside
  # a test_paths.txt. -Also is environment on top of the usual, -More further arguments, and -Then
  # changes the tree before the run.
  function Invoke-Dev([string]$command, [bool]$cache, $ninja, [string]$configure, [string]$buildError = '',
                      [hashtable]$Also = @{}, [string[]]$More = @(), [scriptblock]$Then = $null) {
    if (Test-Path -LiteralPath $buildDir) { Remove-Item -LiteralPath $buildDir -Recurse -Force }
    [void](New-Item -ItemType Directory -Force -Path $buildDir)
    if ($cache) { [IO.File]::WriteAllText((Join-Path $buildDir 'CMakeCache.txt'), "CMAKE_MAKE_PROGRAM:FILEPATH=ninja`n") }
    if ($null -ne $ninja) { [IO.File]::WriteAllText((Join-Path $buildDir 'build.ninja'), $ninja) }
    if ($buildError) { [IO.File]::WriteAllText((Join-Path $buildDir 'test_paths.txt'), $paths) }
    if (Test-Path -LiteralPath $stubLog) { Remove-Item -LiteralPath $stubLog -Force }
    if ($Then) { & $Then }
    $saved = @{}
    $set = @{
      PATH = "$stub$([IO.Path]::PathSeparator)$env:PATH"; VSCMD_VER = 'stub'; ENGINE_CCACHE = '0'
      ENGINE_SHADER_CACHE = '0'; STUB_CMAKE_LOG = $stubLog; STUB_CONFIGURE = $configure
      STUB_BUILD_ERROR = $buildError
    }
    foreach ($k in $Also.Keys) { $set[$k] = $Also[$k] }
    foreach ($k in $set.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $set[$k]) }
    try {
      $r = Invoke-TestChild -Script (Join-Path $devRoot 'tools/dev.ps1') -Arguments (@($command, '-Preset', $preset) + $More) -HostPath $pwsh -HostArguments '-NonInteractive'
      $out = $r.Out
      $code = $r.Code
    } finally {
      foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
    }
    $calls = if (Test-Path -LiteralPath $stubLog) { @(Get-Content -LiteralPath $stubLog) } else { @() }
    # What kind each call was: a configure starts with --preset, a build with --build.
    $kinds = @($calls | ForEach-Object { if ($_ -match '^--build\b') { 'build' } elseif ($_ -match '^--preset\b') { 'configure' } else { "other: $_" } })
    $ledger = Join-Path $buildDir 'test-ledger.jsonl'
    $entries = @(if (Test-Path -LiteralPath $ledger -PathType Leaf) { Get-Content -LiteralPath $ledger })
    return [pscustomobject]@{ Out = $out; Code = $code; Kinds = ($kinds -join ','); Ledger = $entries }
  }

  $r = Invoke-Dev 'build' $true $real 'mend'
  Test-That 'dev.ps1 build: a configured tree is built and not configured again' { $r.Code -eq 0 -and $r.Kinds -eq 'build' }
  $r = Invoke-Dev 'build' $true $emptyish 'mend'
  Test-That 'dev.ps1 build: a 2-byte build.ninja is named and configured again, then built' {
    $r.Code -eq 0 -and $r.Kinds -eq 'configure,build' -and
    $r.Out -match 'holds no build statement \(2 bytes\)' -and $r.Out -match 'configuring again'
  }
  $r = Invoke-Dev 'build' $true $null 'mend'
  Test-That 'dev.ps1 build: a missing build.ninja beside a cache is named and configured again, then built' {
    $r.Code -eq 0 -and $r.Kinds -eq 'configure,build' -and $r.Out -match 'build\.ninja is missing'
  }
  $r = Invoke-Dev 'build' $false $null 'mend'
  Test-That 'dev.ps1 build: a tree never configured is configured with no warning' {
    $r.Code -eq 0 -and $r.Kinds -eq 'configure,build' -and $r.Out -notmatch 'configuring again'
  }
  $r = Invoke-Dev 'build' $true $emptyish 'leave'
  Test-That 'dev.ps1 build: a configure that leaves build.ninja empty is refused, nothing built, -Fresh named' {
    $r.Code -ne 0 -and $r.Kinds -eq 'configure' -and $r.Out -match 'not configured after a configure' -and $r.Out -match '-Fresh'
  }
  $r = Invoke-Dev 'test' $true $emptyish 'leave'
  Test-That 'dev.ps1 test: the same tree is refused before any test runs' {
    $r.Code -ne 0 -and $r.Kinds -eq 'configure' -and $r.Out -match 'holds no build statement' -and $r.Out -match 'not configured after a configure'
  }
  $r = Invoke-Dev 'build' $true $real 'mend' $cl
  Test-That 'dev.ps1 build: an error naming a path macro is configured for and built once more (T395)' {
    $r.Code -eq 0 -and $r.Kinds -eq 'build,configure,build' -and $r.Out -match 'an error names ENGINE_SOURCE_DIR'
  }
  $r = Invoke-Dev 'build' $true $real 'mend' "a.cpp(3): error C2065: 'y': undeclared identifier"
  Test-That 'dev.ps1 build: any other compile error fails at once, not configured again' {
    $r.Code -ne 0 -and $r.Kinds -eq 'build' -and $r.Out -match 'build failed'
  }
  # A tree this build configured itself: the list of readers is new, so the error is the source's own.
  # The stand-in writes no test_paths.txt, so the one Invoke-Dev put there is the configure's.
  $env:STUB_BUILD_ALWAYS_FAILS = '1'
  try { $r = Invoke-Dev 'build' $true $emptyish 'mend' $cl } finally { $env:STUB_BUILD_ALWAYS_FAILS = $null }
  Test-That 'dev.ps1 build: a path macro named in a tree this build has just configured is not configured for again' {
    $r.Code -ne 0 -and $r.Kinds -eq 'configure,build' -and $r.Out -match 'build failed'
  }
  # The image being linked refused (LNK1136, T473; its parts are tested in tools/linux-build.Tests.ps1).
  $refusal = Join-Path $root 'refused.txt'
  $badImage = { foreach ($name in 'x.exe', 'x.ilk') { [IO.File]::WriteAllText((Join-Path $buildDir $name), 'bad') } }
  $keptImages = { @(Get-ChildItem -LiteralPath (Join-Path $buildDir 'lnk1136') -Recurse -File -ErrorAction Ignore | ForEach-Object Name | Sort-Object) -join ',' }
  $refuse = { param($named) [IO.File]::WriteAllLines($refusal, [string[]]@('[1/2] Linking CXX executable x.exe', 'FAILED: [code=1136] x.exe ', "$named : fatal error LNK1136: invalid or corrupt file")) }
  & $refuse 'x.exe'
  $r = Invoke-Dev 'build' $true $real 'mend' -Also @{ STUB_BUILD_REFUSED = $refusal; STUB_BUILD_REFUSALS = '1' } -Then $badImage
  Test-That 'dev.ps1 build: an image its own link refuses is moved aside with its .ilk and built once more (T473)' {
    $r.Code -eq 0 -and $r.Kinds -eq 'build,build' -and $r.Out -match 'LNK1136 in x\.exe, the image being linked' -and
    (& $keptImages) -eq 'x.exe,x.ilk' -and -not (Test-Path -LiteralPath (Join-Path $buildDir 'x.exe'))
  }
  $r = Invoke-Dev 'build' $true $real 'mend' -Also @{ STUB_BUILD_REFUSED = $refusal; STUB_BUILD_REFUSALS = '9' } -Then $badImage
  Test-That 'dev.ps1 build: refused again it fails, naming the image, with no third build' {
    $r.Code -ne 0 -and $r.Kinds -eq 'build,build' -and $r.Out -match 'LNK1136 again, in x\.exe'
  }
  & $refuse 'y.lib'
  $r = Invoke-Dev 'build' $true $real 'mend' -Also @{ STUB_BUILD_REFUSED = $refusal; STUB_BUILD_REFUSALS = '1' } -Then $badImage
  Test-That 'dev.ps1 build: an LNK1136 that names a library fails at once, nothing moved' {
    $r.Code -ne 0 -and $r.Kinds -eq 'build' -and (& $keptImages) -eq '' -and (Test-Path -LiteralPath (Join-Path $buildDir 'x.exe'))
  }

  # --- what a run writes down (roadmap T401; docs/ci/run-records.md) -------------------------------
  # The parts of tools/lib/RunRecord.psm1 first.
  $noon = [datetime]'2026-12-22T12:00:00'
  Test-That 'an edge line: the time, the preset, what ended, the seconds and the detail' {
    (Format-RunEdge -Edge 'build done' -Preset 'msvc-debug' -At $noon.AddSeconds(212.4) -Since $noon) -eq 'edge: 2026-12-22 12:03:32 msvc-debug build done (212.4 s)' -and
    (Format-RunEdge -Edge 'tests begun' -Preset 'msvc-debug' -At $noon -Since $null -Detail 'affected') -eq 'edge: 2026-12-22 12:00:00 msvc-debug tests begun (affected)' -and
    (Format-RunEdge -Edge 'link repair begun' -Preset 'msvc-debug' -At $noon) -eq 'edge: 2026-12-22 12:00:00 msvc-debug link repair begun'
  }
  # The end of a run as CTest prints it: the skipped are in the total and not among its failed.
  $mixed = @(
    '1/8 Test #161: renderer.3 .......................***Timeout 600.02 sec', '',
    '88% tests passed, 1 tests failed out of 8', '', 'Label Time Summary:', 'gpu                 = 10968.97 sec*proc (6 tests)', '',
    'Total Test time (real) = 6457.33 sec', '', 'The following tests did not run:',
    "`t199 - engine_view.2 (Skipped)", "`t200 - engine_view.3 (Skipped)", "`t201 - switched_off (Disabled)", '',
    'The following tests FAILED:', "`t161 - renderer.3 (Timeout)                              config_invariant gpu renderer unit",
    'Errors while running CTest')
  Test-That 'a CTest summary: skipped tests are taken out of the passed, a disabled one is in no count' {
    $s = ConvertFrom-CTestSummary -Lines $mixed -Exit 8
    $s.Passed -eq 5 -and $s.Failed -eq 1 -and $s.Skipped -eq 2 -and ($s.FailedTests -join ',') -eq 'renderer.3'
  }
  Test-That 'no summary: zeros when ctest exited 0 (nothing selected), not known when it did not' {
    $none = ConvertFrom-CTestSummary -Lines @('Test project /x') -Exit 0
    $lost = ConvertFrom-CTestSummary -Lines @() -Exit 8
    $none.Passed -eq 0 -and $none.Failed -eq 0 -and $none.Skipped -eq 0 -and $null -eq $lost.Passed -and $null -eq $lost.Failed -and $null -eq $lost.Skipped
  }

  function New-Pass($exit, [string[]]$lines, [double]$seconds = 60.5, [string]$log = '') {
    [pscustomobject]@{ Seconds = $seconds; Exit = $exit; Log = $log; Summary = $(if ($null -eq $exit) { $null } else { ConvertFrom-CTestSummary -Lines $lines -Exit $exit }) }
  }
  function New-Run([object[]]$passes, [string]$filter = '', [bool]$affected = $false, $identity = $null) {
    [pscustomobject]@{ Began = $noon; Preset = 'msvc-debug'; Filter = $filter; Affected = $affected; Base = 'main'; Jobs = 3
                       NoDriver = $true; SkipInvariantGpu = $false; Case = ''; Cases = $null; Identity = $identity; Passes = $passes }
  }
  $known = [pscustomobject]@{ Commit = 'c0'; Tree = 't0'; Dirty = $true; BaseCommit = 'b0' }
  $green = @('100% tests passed, 0 tests failed out of 3')
  $text = ConvertTo-TestLedgerLine -Run (New-Run @((New-Pass 0 $green 10.04 'LastTest-1.log'), (New-Pass 8 $mixed 20.5 'LastTest-2.log')) '' $true $known) -Ended $noon.AddMinutes(1)
  Test-That 'the ledger line: one line, every field in its place, two passes added up' {
    $fields = ($text | ConvertFrom-Json).PSObject.Properties.Name -join ','
    $text -notmatch '[\r\n]' -and
    $fields -eq 'began,ended,commit,tree,dirty,preset,select,filter,base,base_commit,jobs,no_driver,skip_invariant_gpu,case,cases,result,passed,failed,skipped,seconds,failed_tests,logs' -and
    $text -match '^\{"began":"2026-12-22T12:00:00[+-]\d\d:\d\d","ended":"2026-12-22T12:01:00[+-]\d\d:\d\d",' -and
    $text.Contains('"commit":"c0","tree":"t0","dirty":true,"preset":"msvc-debug","select":"affected","filter":null,"base":"main","base_commit":"b0","jobs":3,"no_driver":true,"skip_invariant_gpu":false,') -and
    $text.EndsWith('"case":null,"cases":null,"result":"failed","passed":8,"failed":1,"skipped":2,"seconds":30.5,"failed_tests":["renderer.3"],"logs":["LastTest-1.log","LastTest-2.log"]}')
  }
  Test-That 'its result: passed, skipped, empty, interrupted and not-run, the counts null where nothing was counted' {
    $line = { param($passes) ConvertTo-TestLedgerLine -Run (New-Run $passes 'gfx') -Ended $noon }
    $skip = @('100% tests passed, 0 tests failed out of 1', 'The following tests did not run:', "`t161 - renderer.3 (Skipped)")
    (& $line @(New-Pass 0 $green)).Contains('"select":"filter","filter":"gfx","base":null,"base_commit":null,') -and
    (& $line @(New-Pass 0 $green)).Contains('"result":"passed","passed":3,"failed":0,"skipped":0,"seconds":60.5,"failed_tests":[],"logs":[]}') -and
    (& $line @(New-Pass 0 $skip)).Contains('"result":"skipped","passed":0,"failed":0,"skipped":1,') -and
    (& $line @(New-Pass 0 @())).Contains('"result":"empty","passed":0,') -and
    (& $line @(New-Pass $null @())).Contains('"result":"interrupted","passed":null,') -and
    (& $line @()).Contains('"commit":null,"tree":null,"dirty":null,') -and
    (& $line @()).Contains('"result":"not-run","passed":null,"failed":null,"skipped":null,"seconds":0')
  }

  $ledgerFile = Join-Path $root 'ledger.jsonl'
  Add-LedgerLine -Path $ledgerFile -Line '{"n":1}'
  Add-LedgerLine -Path $ledgerFile -Line '{"n":2}'
  Test-That 'a line is added beside the one that is there, each ended' { [IO.File]::ReadAllText($ledgerFile) -ceq "{`"n`":1}`n{`"n`":2}`n" }
  Test-That 'a torn last line is closed before the next, and a line with a break in it is refused' {
    $torn = Join-Path $root 'torn.jsonl'
    [IO.File]::WriteAllText($torn, "{`"n`":1}`n{`"n`"")
    Add-LedgerLine -Path $torn -Line '{"n":3}'
    $refused = $false
    try { Add-LedgerLine -Path $torn -Line "a`nb" } catch { $refused = $true }
    $refused -and [IO.File]::ReadAllText($torn) -ceq "{`"n`":1}`n{`"n`"`n{`"n`":3}`n"
  }
  Test-That 'a file somebody holds is waited for and then given up on, and a missing directory is not waited for' {
    $before = [IO.File]::ReadAllText($ledgerFile)
    $held = [IO.FileStream]::new($ledgerFile, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    $gaveUp = $false
    try { try { Add-LedgerLine -Path $ledgerFile -Line '{"n":9}' -WaitMs 100 } catch { $gaveUp = $true } } finally { $held.Dispose() }
    $nowhere = $false
    try { Add-LedgerLine -Path (Join-Path $root 'no-such-directory/ledger.jsonl') -Line '{}' -WaitMs 2147483647 } catch { $nowhere = $true }
    $gaveUp -and $nowhere -and [IO.File]::ReadAllText($ledgerFile) -ceq $before
  }
  # Three processes at once on one ledger: every line whole, none lost.
  $adder = Join-Path $root 'adder.ps1'
  [IO.File]::WriteAllText($adder, @'
param([string]$Module, [string]$Path, [int]$Who)
$ErrorActionPreference = 'Stop'
Import-Module $Module -Force
foreach ($i in 1..40) { Add-LedgerLine -Path $Path -Line ('{"who":' + $Who + ',"i":' + $i + ',"pad":"' + ('x' * 300) + '"}') -WaitMs 60000 }
'@)
  $shared = Join-Path $root 'shared.jsonl'
  $module = Join-Path $PSScriptRoot 'lib/RunRecord.psm1'
  $adders = @(1..3 | ForEach-Object {
      Start-TestChild -Script $adder -ArgumentList @('-Module', "`"$module`"", '-Path', "`"$shared`"", '-Who', "$_") -Log (Join-Path $root "adder$_.log") -HostPath $pwsh -HostArguments '-NonInteractive'
    })
  $adders | Wait-Process -Timeout 120
  Test-That 'three processes adding forty lines each at once: 120 whole lines, each once' {
    $lines = @([IO.File]::ReadAllLines($shared))
    $whole = @($lines | Where-Object { $_ -match '^\{"who":[123],"i":\d+,"pad":"x{300}"\}$' })
    $lines.Count -eq 120 -and $whole.Count -eq 120 -and @($lines | Select-Object -Unique).Count -eq 120
  }

  # The commit a run is tied to, over a repository made here.
  $repo = Join-Path $root 'identity'
  [void](New-Item -ItemType Directory -Force -Path $repo)
  [IO.File]::WriteAllText((Join-Path $repo 'a.txt'), 'a')
  & git -C $repo init -q 2>$null
  & git -C $repo add a.txt 2>$null
  & git -C $repo -c user.name=t -c user.email=t@example.invalid -c commit.gpgsign=false commit -q -m one 2>$null
  $head = "$(& git -C $repo rev-parse HEAD 2>$null)"
  $clean = Get-TreeIdentity -Root $repo -Base 'HEAD'
  [IO.File]::WriteAllText((Join-Path $repo 'b.txt'), 'b')
  $dirty = Get-TreeIdentity -Root $repo -Base 'no-such-branch'
  $noRepo = Get-TreeIdentity -Root (Join-Path $root 'trees')
  Test-That 'the identity: the commit, its tree, the base, and dirty with an untracked file' {
    $head -match '^[0-9a-f]{40}' -and $clean.Commit -eq $head -and $clean.Tree -match '^[0-9a-f]{40}' -and $clean.Tree -ne $head -and
    $clean.BaseCommit -eq $head -and $clean.Dirty -eq $false -and $dirty.Dirty -eq $true -and $dirty.Commit -eq $head -and $null -eq $dirty.BaseCommit
  }
  Test-That 'outside a checkout every part of it is null' { $null -eq $noRepo.Commit -and $null -eq $noRepo.Tree -and $null -eq $noRepo.Dirty }

  # And dev.ps1 itself.
  $edge = 'edge: \d{4}-\d\d-\d\d \d\d:\d\d:\d\d stub-preset'
  $r = Invoke-Dev 'build' $false $null 'mend'
  Test-That 'dev.ps1 build prints its edges in order, and says the compiler cache is off and why' {
    $r.Code -eq 0 -and $r.Out -match "(?s)$edge configure done \(\d+\.\d s\).*$edge build done \(\d+\.\d s\).*ccache: off for this build \(not a git checkout\)" -and $r.Ledger.Count -eq 0
  }
  $r = Invoke-Dev 'build' $true $real 'mend' -Also @{ STUB_BUILD_EXIT = '3' }
  Test-That 'dev.ps1 build: a build that fails has its edge too, and fails as before' {
    $r.Code -eq 1 -and $r.Out -match "$edge build failed \(" -and $r.Out -match 'build failed \(3\)' -and $r.Out -notmatch 'link repair'
  }
  $r = Invoke-Dev 'test' $true $real 'mend' -Also @{ STUB_BUILD_EXIT = '3' }
  Test-That 'dev.ps1 test: a build that fails leaves a not-run line' {
    $r.Code -eq 1 -and $r.Ledger.Count -eq 1 -and $r.Ledger[0].Contains('"result":"not-run"') -and $r.Out -notmatch 'tests begun'
  }
  $canned = Join-Path $root 'ctest-out.txt'
  [IO.File]::WriteAllLines($canned, [string[]]$mixed)
  $r = Invoke-Dev 'test' $true $real 'mend' -Also @{ STUB_CTEST_OUT = $canned; STUB_CTEST_EXIT = '8' } -More @('-Filter', 'renderer', '-Jobs', '2')
  Test-That 'dev.ps1 test: a failed run fails as before, with both edges and one ledger line' {
    $r.Code -eq 1 -and $r.Out -match 'tests failed \(8\)' -and
    $r.Out -match "(?s)$edge build done .*$edge tests begun \(filter\).*$edge tests done \(\d+\.\d s, filter: 5 passed, 1 failed, 2 skipped\)" -and
    $r.Ledger.Count -eq 1 -and $r.Ledger[0].Contains('"commit":null,') -and $r.Ledger[0].Contains('"select":"filter","filter":"renderer",') -and
    $r.Ledger[0].Contains('"jobs":2,') -and $r.Ledger[0].Contains('"result":"failed","passed":5,"failed":1,"skipped":2,') -and $r.Ledger[0].Contains('"failed_tests":["renderer.3"]')
  }
  [IO.File]::WriteAllLines($canned, [string[]]@('100% tests passed, 0 tests failed out of 2', '', 'The following tests did not run:', "`t161 - renderer.3 (Skipped)"))
  $r = Invoke-Dev 'test' $true $real 'mend' -Also @{ STUB_CTEST_OUT = $canned }
  Test-That 'dev.ps1 test: a run that gave up on the lock still exits 75, and its line is written on the way out' {
    $r.Code -eq 75 -and $r.Ledger.Count -eq 1 -and $r.Ledger[0].Contains('"result":"skipped","passed":1,"failed":0,"skipped":1,')
  }
  [IO.File]::WriteAllLines($canned, [string[]]$green)
  $inTheWay = { [void](New-Item -ItemType Directory -Force -Path (Join-Path $buildDir 'test-ledger.jsonl')) }
  $r = Invoke-Dev 'test' $true $real 'mend' -Also @{ STUB_CTEST_OUT = $canned } -Then $inTheWay
  Test-That 'dev.ps1 test: a ledger that cannot be written is one line, and the green run stays green' {
    $r.Code -eq 0 -and ([regex]::Matches($r.Out, 'record: adding to the test ledger failed, and the run goes on: ')).Count -eq 1 -and $r.Out -match '3 passed, 0 failed, 0 skipped'
  }

  # --- one case alone (roadmap T524; docs/ci/one-case.md) ------------------------------------------
  # The parts of tools/lib/TestCase.psm1 first, over logs written here in CTest's form.
  Test-That 'a case''s name as one pattern: a comma and a backslash are ?, text outside ASCII is *, the rest as it was' {
    (ConvertTo-TestCasePattern 'process: spawn, read a line, and collect') -ceq 'process: spawn? read a line? and collect' -and
    (ConvertTo-TestCasePattern "guards: depth $([char]0x2014)$([char]0x2014) a\b") -ceq 'guards: depth * a?b' -and
    (ConvertTo-TestCasePattern 'FlatMap: "x" (y) * $1 ?') -ceq 'FlatMap: "x" (y) * $1 ?'
  }
  Test-That 'an empty name, a blank one and one with a line''s end are refused, a plain one is not' {
    (Get-TestCaseRefusal '') -match 'it is empty' -and (Get-TestCaseRefusal '  ') -match 'it is empty' -and
    (Get-TestCaseRefusal "a`nb") -match 'control character' -and (Get-TestCaseRefusal 'FlatMap: empty') -ceq ''
  }
  function New-LogTest([string]$name, [string[]]$output) {
    @("1/2 Testing: $name", "1/2 Test: $name", "Command: `"engine_${name}_tests`" `"--duration=true`"", 'Directory: /x', 'Output:',
      '----------------------------------------------------------') + $output + @('<end of output>', 'Test time =   0.10 sec', '')
  }
  $caseLog = Join-Path $root 'last-test.log'
  $begins = { param([int]$n, [string]$name) "engine-test: case $n begins: $name" }
  $setLog = { param([string[]]$lines) [IO.File]::WriteAllLines($caseLog, $lines) }
  $flat = 'FlatMap: empty map behaves'
  & $setLog ((New-LogTest 'containers' @((& $begins 1 $flat), '[doctest] Status: SUCCESS!')) + (New-LogTest 'base' @('[doctest] Status: SUCCESS!')))
  $one = Get-TestCaseVerdict -Log $caseLog -Pattern 'FlatMap*'
  Test-That 'one case in one of two tests: the test and the case by name, the one that ran none, and the count' {
    $one.Ok -and $one.Cases -eq 1 -and ($one.Lines -join '|') -ceq
      "test-case: containers ran 1: $flat|test-case: ran none: base|test-case: 'FlatMap*' ran 1 case(s) in 1 of 2 test(s) started"
  }
  & $setLog ((New-LogTest 'containers' @((& $begins 1 'a'), (& $begins 2 'b'))) + (New-LogTest 'containers' @((& $begins 1 'a'), (& $begins 2 'b'))))
  Test-That 'a test run twice in one log counts its cases once' {
    $v = Get-TestCaseVerdict -Log $caseLog -Pattern '*'
    $v.Cases -eq 2 -and $v.Lines[0] -ceq 'test-case: containers ran 2: a | b'
  }
  & $setLog (New-LogTest 'containers' @(1..10 | ForEach-Object { & $begins $_ "case $_" }))
  Test-That 'a pattern that matched ten cases of one test names eight and says how many more, and counts ten' {
    $v = Get-TestCaseVerdict -Log $caseLog -Pattern 'case *'
    $v.Cases -eq 10 -and $v.Lines[0] -ceq "test-case: containers ran 10: $(@(1..8 | ForEach-Object { "case $_" }) -join ' | ') | and 2 more"
  }
  & $setLog (New-LogTest 'texture' @((& $begins 1 'a'), "[doctest] doctest ver$(& $begins 2 'b')", '==7==ERROR: AddressSanitizer: stack-use-after-scope'))
  Test-That 'a process that ended inside its second case has run two, one of them said in the middle of a line' {
    (Get-TestCaseVerdict -Log $caseLog -Pattern '*').Cases -eq 2
  }
  $noCase = (New-LogTest 'containers' @('[doctest] Status: SUCCESS!')) + (New-LogTest 'base' @('[doctest] Status: SUCCESS!'))
  & $setLog $noCase
  Test-That 'no case in the tests started, and no log at all, are each a failure that says which' {
    $none = Get-TestCaseVerdict -Log $caseLog -Pattern 'x'
    $lost = Get-TestCaseVerdict -Log (Join-Path $root 'no-such.log') -Pattern 'x'
    $null_ = Get-TestCaseVerdict -Log $null -Pattern 'x'
    -not $none.Ok -and $none.Cases -eq 0 -and $none.Lines[-1] -match 'ran no case in the 2 test\(s\) started, which is a failure' -and
    -not $lost.Ok -and $lost.Lines[-1] -match 'no test that holds cases was selected' -and -not $null_.Ok
  }
  # And dev.ps1 itself: what ctest is asked, what the run says and how it ends.
  $asked = Join-Path $root 'ctest-asked.txt'
  $caseEnv = @{ STUB_CTEST_OUT = $canned; STUB_CTEST_LOG = $caseLog; STUB_CTEST_ASKED = $asked }
  & $setLog ((New-LogTest 'containers' @((& $begins 1 $flat))) + (New-LogTest 'base' @('ok')))
  $r = Invoke-Dev 'test' $true $real 'mend' -Also $caseEnv -More @('-Filter', '^(containers|base)$', '-Case', 'FlatMap: empty, map')
  $given = @(Get-Content -LiteralPath $asked)
  Test-That 'dev.ps1 test -Case: the pattern goes by the variable, and the selection keeps to the tests that run cases' {
    $given[0] -ceq 'FlatMap: empty? map' -and
    ($given[1..($given.Count - 1)] -join '|') -ceq "--preset|$preset|-R|^(containers|base)`$|-L|^unit`$|-LE|^(frame_loop|generators)`$"
  }
  Test-That 'dev.ps1 test -Case: green with the count said, a log and a ledger line that say a case was named' {
    $r.Code -eq 0 -and $r.Out.Contains("test-case: 'FlatMap: empty? map' ran 1 case(s) in 1 of 2 test(s) started") -and
    $r.Ledger.Count -eq 1 -and $r.Ledger[0].Contains('"case":"FlatMap: empty? map","cases":1,"result":"passed",') -and
    $r.Ledger[0] -match '"logs":\["LastTest-\d{8}-\d{6}-filter-case\.log"\]'
  }
  & $setLog $noCase
  $r = Invoke-Dev 'test' $true $real 'mend' -Also $caseEnv -More @('-Filter', 'containers', '-Case', 'nothing of this name')
  Test-That 'dev.ps1 test -Case: tests that passed without running the case are a failed run, empty in the ledger' {
    $r.Code -eq 1 -and $r.Out -match "no case ran: -Case 'nothing of this name'" -and $r.Out -match 'ran none: containers, base' -and
    $r.Ledger[0].Contains('"cases":0,"result":"empty",')
  }
  & $setLog (New-LogTest 'containers' @((& $begins 1 $flat)))
  $r = Invoke-Dev 'test' $true $real 'mend' -Also ($caseEnv + @{ STUB_CTEST_EXIT = '8' }) -More @('-Filter', 'containers', '-Case', $flat)
  Test-That 'dev.ps1 test -Case: a case that fails is the tests'' failure, with the count said first' {
    $r.Code -eq 1 -and $r.Out -match "(?s)ran 1 case\(s\).*tests failed \(8\)" -and $r.Ledger[0].Contains('"cases":1,"result":"failed",')
  }
  $r = Invoke-Dev 'test' $true $real 'mend' -Also ($caseEnv + @{ ENGINE_TEST_CASE = 'left behind' }) -More @('-Filter', 'containers')
  $given = @(Get-Content -LiteralPath $asked)
  Test-That 'dev.ps1 test with no -Case: a pattern left in the session is not handed on, and nothing is asked of the cases' {
    $r.Code -eq 0 -and $given[0] -ceq '' -and ($given -join '|') -ceq "|--preset|$preset|-R|containers" -and
    $r.Out -notmatch 'test-case: ' -and $r.Ledger[0].Contains('"case":null,"cases":null,"result":"passed",')
  }
  Test-That 'dev.ps1 refuses -Case with a blank name, on a command that is no test run, and with -SkipInvariantGpu, before it builds' {
    $blank = Invoke-Dev 'test' $true $real 'mend' -Also $caseEnv -More @('-Case', ' ')
    $build = Invoke-Dev 'build' $true $real 'mend' -Also $caseEnv -More @('-Case', 'x')
    $gate = Invoke-Dev 'test' $true $real 'mend' -Also $caseEnv -More @('-Case', 'x', '-SkipInvariantGpu')
    $blank.Code -eq 1 -and $blank.Kinds -eq '' -and $blank.Out -match "-Case is a doctest case's whole name" -and
    $build.Code -eq 1 -and $build.Kinds -eq '' -and $build.Out -match "-Case is a test run's" -and
    $gate.Code -eq 1 -and $gate.Kinds -eq '' -and $gate.Out -match '-Case runs one case, and -SkipInvariantGpu'
  }

  # The cache on, which is Windows only (Get-CcachePlan): the scratch root made a repository, so
  # that ENGINE_CCACHE=1 turns it on, and a tree that already carries the launcher the plan wants.
  if ($isWin) {
    & git -C $devRoot init -q 2>$null
    $common = "$(& git -C $devRoot rev-parse --path-format=absolute --git-common-dir 2>$null)"
    $plan = Get-CcachePlan -Kind primary -Setting '1' -Exe (Join-Path $stub 'ccache.cmd') -Version ([version]'4.13.1') `
                           -MainRoot ([IO.Path]::GetFullPath((Split-Path -Parent $common))) -CacheDir '' -IsWindows $true
    $counters = Join-Path $root 'ccache'
    [void](New-Item -ItemType Directory -Force -Path $counters)
    $cached = {
      [IO.File]::AppendAllText((Join-Path $buildDir 'CMakeCache.txt'), "CMAKE_CXX_COMPILER_LAUNCHER:STRING=$($plan.Launcher)`n")
      [IO.File]::WriteAllText((Join-Path $counters 'machine.txt'), "cache_miss`t10`ndirect_cache_hit`t90`npreprocessed_cache_hit`t10`n")
      [IO.File]::WriteAllText((Join-Path $counters 'after.txt'), "cache_miss`t15`ndirect_cache_hit`t108`npreprocessed_cache_hit`t12`n")
      [IO.File]::WriteAllText((Join-Path $counters 'own.txt'), "cache_miss`t1`ndirect_cache_hit`t3`nlocal_storage_hit`t6`nmax_cache_size_kibibyte`t5242880`nmax_files_in_cache`t0`npreprocessed_cache_hit`t0`n")
    }
    $r = Invoke-Dev 'build' $true $real 'mend' -Also @{ ENGINE_CCACHE = '1'; ENGINE_CCACHE_DIR = ''; STUB_CCACHE = $counters } -Then $cached
    Test-That 'dev.ps1 build with the cache on: this build''s own counts, not the machine''s, and the machine''s behind them' {
      $r.Code -eq 0 -and $r.Kinds -eq 'build' -and
      $r.Out.Contains('ccache: 3 of 4 compiles from the cache (75.0%: 3 direct, 0 preprocessed), 1 compiled, 0 not cacheable; the machine''s counters 100 hits, 10 misses before and 120, 15 after')
    }
    $r = Invoke-Dev 'build' $true $real 'mend' -Also @{ ENGINE_CCACHE = '1'; ENGINE_CCACHE_DIR = ''; STUB_CCACHE = (Join-Path $root 'no-counters') } -Then $cached
    Test-That 'dev.ps1 build: a ccache that answers nothing is said so, and the build stays green' {
      $r.Code -eq 0 -and $r.Out -match 'ccache: this build''s own counts were not read; the machine''s counters were not read'
    }
  }
  Test-That 'no child was lost after the last check above' { $true }
}
finally {
  if ($KeepTemp -or $failures.Count -gt 0) { Write-Host "scratch kept: $root" }
  else { Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
