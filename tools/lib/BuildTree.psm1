# Whether a preset's build tree is configured, for tools/dev.ps1 (roadmap T320; docs/ci/what-to-run.md,
# "A tree that is configured and holds nothing to build"). Tested by tools/build-tree.Tests.ps1.
#
# A tree is configured when it has a CMakeCache.txt and a build.ninja that holds at least one build
# statement, in itself or in a file it includes. Batch 87 found a slot's build/msvc-minimal with a
# real CMakeCache.txt beside a build.ninja of 2 bytes: dev.ps1 then took the tree as configured,
# ninja answered that there was no work to do, the build exited 0, and a six-day-old test
# executable ran as if it were the change's. Existence was the whole test; a file with nothing to
# build in it is now as unconfigured as no file.

Set-StrictMode -Version Latest

# Whether a ninja file, or one it names by `include` or `subninja` (relative to the build
# directory, as CMake writes them), holds a `build` statement. Each file is read only until its
# first match; CMake's Ninja generator puts the build statements in build.ninja itself.
function Test-NinjaHasBuildStatement([string]$Path, [string]$BuildDir, [int]$Depth = 0) {
  if ($Depth -gt 4 -or -not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
  if (Select-String -LiteralPath $Path -Pattern '^build\s' -List -Quiet) { return $true }
  foreach ($m in @(Select-String -LiteralPath $Path -Pattern '^(include|subninja)\s+(\S+)\s*$')) {
    $inner = $m.Matches[0].Groups[2].Value
    if (-not [System.IO.Path]::IsPathRooted($inner)) { $inner = Join-Path $BuildDir $inner }
    if (Test-NinjaHasBuildStatement -Path $inner -BuildDir $BuildDir -Depth ($Depth + 1)) { return $true }
  }
  return $false
}

<#
.SYNOPSIS
  The state of a build tree: Configured, State and a Reason a person can read.

.DESCRIPTION
  State is one of
    configured        CMakeCache.txt, and a build.ninja with a build statement
    unconfigured      no CMakeCache.txt: a tree never configured, or one a failed first configure left
    ninja-missing     CMakeCache.txt with no build.ninja beside it (a configure that failed or stopped
                      before it generated)
    ninja-empty       CMakeCache.txt beside a build.ninja that holds no build statement
  Only the last two are surprises worth a line; the first is an ordinary first build.
#>
function Get-BuildTreeState {
  param([Parameter(Mandatory)][string]$BuildDir)
  $cache = Join-Path $BuildDir 'CMakeCache.txt'
  $ninja = Join-Path $BuildDir 'build.ninja'
  $state = {
    param($name, $configured, $reason)
    [pscustomobject]@{ Configured = $configured; State = $name; Reason = $reason }
  }
  if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) {
    return (& $state 'unconfigured' $false 'no CMakeCache.txt')
  }
  if (-not (Test-Path -LiteralPath $ninja -PathType Leaf)) {
    return (& $state 'ninja-missing' $false 'build.ninja is missing beside its CMakeCache.txt')
  }
  if (-not (Test-NinjaHasBuildStatement -Path $ninja -BuildDir $BuildDir)) {
    $bytes = (Get-Item -LiteralPath $ninja).Length
    return (& $state 'ninja-empty' $false ("build.ninja holds no build statement ({0} bytes) beside its CMakeCache.txt" -f $bytes))
  }
  return (& $state 'configured' $true 'configured')
}

<#
.SYNOPSIS
  The path macros a failed build's errors name (ENGINE_SOURCE_DIR and its kin), or nothing.

.DESCRIPTION
  A test source is compiled with a path only when the configure found that it reads it (roadmap T395;
  cmake/EngineTestPaths.cmake, docs/ci/test-paths.md), so a source that starts to read one in a tree
  configured before fails to compile until the tree is configured again: on the word the macro is
  defined as there, <macro>_not_given_configure_again, or on the macro's own name where it has none.
  The names are the `name|<macro>` lines of the tree's test_paths.txt; a tree without the file has none.
  An error that only quotes such a name costs one configure and one more build, and fails again.
#>
function Find-MissingTestPath {
  param([AllowNull()][AllowEmptyCollection()][AllowEmptyString()][string[]]$Lines, [Parameter(Mandatory)][string]$BuildDir)
  $list = Join-Path $BuildDir 'test_paths.txt'
  if (-not (Test-Path -LiteralPath $list -PathType Leaf)) { return }
  $names = @(Get-Content -LiteralPath $list | Where-Object { $_ -clike 'name|*' } | ForEach-Object { $_.Substring(5) })
  $errors = @($Lines | Where-Object { "$_" -cmatch '\berror\b' })
  foreach ($name in $names) {
    if (@($errors | Where-Object { $_ -cmatch "\b$([regex]::Escape($name))(_not_given_configure_again)?\b" }).Count -gt 0) { $name }
  }
}

Export-ModuleMember -Function Get-BuildTreeState, Find-MissingTestPath
