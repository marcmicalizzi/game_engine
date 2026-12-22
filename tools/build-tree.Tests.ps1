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

      pwsh tools/build-tree.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/BuildTree.psm1') -Force

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what) }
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
  # STUB_BUILD_ALWAYS_FAILS as well, after one too).
  [IO.File]::WriteAllText((Join-Path $stub 'cmake.ps1'), @'
Add-Content -LiteralPath $env:STUB_CMAKE_LOG -Value ($args -join ' ')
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
exit 0
'@)
  if ($isWin) {
    [IO.File]::WriteAllText((Join-Path $stub 'cmake.cmd'), "@`"$pwsh`" -NoProfile -NonInteractive -File `"$stub\cmake.ps1`" %*`r`n")
  } else {
    $sh = Join-Path $stub 'cmake'
    [IO.File]::WriteAllText($sh, "#!/bin/sh`nexec `"$pwsh`" -NoProfile -NonInteractive -File `"$stub/cmake.ps1`" `"`$@`"`n")
    & chmod +x $sh
  }
  $preset = 'stub-preset'
  $buildDir = Join-Path $devRoot "build/$preset"

  # One run of the copied dev.ps1: the tree set up as asked, its output, exit code and the calls.
  # $buildError is the line a build fails with until the tree is configured, beside a test_paths.txt.
  function Invoke-Dev([string]$command, [bool]$cache, $ninja, [string]$configure, [string]$buildError = '') {
    if (Test-Path -LiteralPath $buildDir) { Remove-Item -LiteralPath $buildDir -Recurse -Force }
    [void](New-Item -ItemType Directory -Force -Path $buildDir)
    if ($cache) { [IO.File]::WriteAllText((Join-Path $buildDir 'CMakeCache.txt'), "CMAKE_MAKE_PROGRAM:FILEPATH=ninja`n") }
    if ($null -ne $ninja) { [IO.File]::WriteAllText((Join-Path $buildDir 'build.ninja'), $ninja) }
    if ($buildError) { [IO.File]::WriteAllText((Join-Path $buildDir 'test_paths.txt'), $paths) }
    if (Test-Path -LiteralPath $stubLog) { Remove-Item -LiteralPath $stubLog -Force }
    $saved = @{}
    $set = @{
      PATH = "$stub$([IO.Path]::PathSeparator)$env:PATH"; VSCMD_VER = 'stub'; ENGINE_CCACHE = '0'
      ENGINE_SHADER_CACHE = '0'; STUB_CMAKE_LOG = $stubLog; STUB_CONFIGURE = $configure
      STUB_BUILD_ERROR = $buildError
    }
    foreach ($k in $set.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $set[$k]) }
    try {
      $out = & $pwsh -NoProfile -NonInteractive -File (Join-Path $devRoot 'tools/dev.ps1') $command -Preset $preset 2>&1 | Out-String
      $code = $LASTEXITCODE
    } finally {
      foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
    }
    $calls = if (Test-Path -LiteralPath $stubLog) { @(Get-Content -LiteralPath $stubLog) } else { @() }
    # What kind each call was: a configure starts with --preset, a build with --build.
    $kinds = @($calls | ForEach-Object { if ($_ -match '^--build\b') { 'build' } elseif ($_ -match '^--preset\b') { 'configure' } else { "other: $_" } })
    return [pscustomobject]@{ Out = $out; Code = $code; Kinds = ($kinds -join ',') }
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
