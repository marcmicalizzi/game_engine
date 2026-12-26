#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/embed-costs.ps1 (roadmap F40). Runs under CTest as `tools.embed_costs`.

.DESCRIPTION
  The reader over build trees written here, no compiler and no shader: one measurement, several (the
  largest, the sums, the two compilers' groups kept apart, the bytes beside each, what the configure
  listed), a tree whose measurements are not what its configure listed, a tree with none, a file that
  is not a measurement refused by its name in the tree, the fixtures under Testing left out, and an
  output that names no path but the build tree it was given.

      pwsh tools/embed-costs.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$Tool = Join-Path $PSScriptRoot 'embed-costs.ps1'
$Pwsh = (Get-Process -Id $PID).Path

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

$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-embed-costs-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $scratch | Out-Null

function Write-File([string]$tree, [string]$path, [string]$text) {
  $full = Join-Path (Join-Path $scratch $tree) $path
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
  [IO.File]::WriteAllText($full, $text)
}

# Runs the tool with <arguments> in the scratch directory; its exit code, output and error.
function Invoke-Tool([string[]]$arguments) {
  Push-Location $scratch
  try {
    $r = Invoke-TestChild -Script $Tool -Arguments $arguments -HostPath $Pwsh -HostArguments '-ExecutionPolicy', 'Bypass'
  } finally { Pop-Location }
  $text = ($r.Lines -join "`n")
  [pscustomobject]@{
    Code = $r.Code; Text = $text; Error = $r.Err
    Json = $(if ($text) { $text | ConvertFrom-Json } else { $null })
  }
}

try {
  Write-Host 'one measurement'
  Write-File 'one' 'domain/gfx/shaders/gfx/src/plain.spv.cpp.cost' "peak_mb 120`nseconds 0.1`n"
  Write-File 'one' 'shaders/embed.txt' "ceiling_mb 1024`nembed plain|a|b|c`n"
  Write-File 'one' 'shaders/pool.txt' "line_mb 1536`n"
  $r = Invoke-Tool @('-BuildDir', 'one')
  Test-That 'is read, its largest and its sum the same' {
    $r.Code -eq 0 -and $r.Json.embedded.measured -eq 1 -and $r.Json.embedded.largest.module -eq 'plain' -and
    $r.Json.embedded.largest.peak_mb -eq 120 -and $r.Json.embedded.sum_peak_mb -eq 120 -and $r.Json.embedded.sum_seconds -eq 0.1
  }
  Test-That 'with nothing beside it: no bytes and no compiler are made up' {
    $null -eq $r.Json.embedded.largest.spirv_bytes -and $null -eq $r.Json.compiler
  }
  Test-That 'the group with no measurement says none and has no largest' {
    $r.Json.shaders.measured -eq 0 -and $null -eq $r.Json.shaders.largest -and $r.Json.shaders.sum_peak_mb -eq 0
  }
  Test-That 'the modules are listed only when asked for' { $null -eq $r.Json.embedded.PSObject.Properties['modules'] }

  Write-Host 'several'
  $gfx = 'domain/gfx/shaders/gfx'
  Write-File 'many' "$gfx/small.spv" ('a' * 8)
  Write-File 'many' "$gfx/large.spv" ('a' * 4000)
  Write-File 'many' "$gfx/small.cost" "peak_mb 300`nseconds 2.5`n"
  Write-File 'many' "$gfx/large.cost" "peak_mb 1784`nseconds 370.7`ncache hit`n"
  Write-File 'many' "$gfx/src/small.spv.cpp.cost" "peak_mb 90`nseconds 0.1`n"
  # The meter writes its lines as they are on every system; a carriage return is still read.
  Write-File 'many' "$gfx/src/large.spv.cpp.cost" "peak_mb 652`r`nseconds 1.2`r`n"
  Write-File 'many' 'systems/water/shaders/water/src/other.spv.cpp.cost' "peak_mb 101`nseconds 0.2`n"
  Write-File 'many' 'shaders/embed.txt' "ceiling_mb 1024`nheader_bytes 1024`nembed small|a|b|c`nembed large|a|b|c`nembed other|a|b|c`n"
  Write-File 'many' 'shaders/pool.txt' "line_mb 1536`nshader small|FALSE|a|b`nshader large|TRUE|a|b`n"
  Write-File 'many' 'CMakeFiles/3.28.3/CMakeCXXCompiler.cmake' "set(CMAKE_CXX_COMPILER_ID `"Clang`")`nset(CMAKE_CXX_COMPILER_VERSION `"18.1.3`")`nset(CMAKE_CXX_COMPILER_VERSION_INTERNAL `"`")`n"
  # A fixture of the tools' own tests, which is no measurement of this build and not even one.
  Write-File 'many' 'Testing/Temporary/work/fixture.spv.cpp.cost' "peak_mb 9999`n"
  $r = Invoke-Tool @('-BuildDir', 'many', '-Modules')
  Test-That 'the embedded modules: the largest, the sum and the seconds' {
    $e = $r.Json.embedded
    $r.Code -eq 0 -and $e.measured -eq 3 -and $e.largest.module -eq 'large' -and $e.largest.peak_mb -eq 652 -and
    $e.largest.seconds -eq 1.2 -and $e.sum_peak_mb -eq 843 -and $e.sum_seconds -eq 1.5
  }
  Test-That 'the shader compiles are a group of their own, a cached one among them' {
    $s = $r.Json.shaders
    $s.measured -eq 2 -and $s.largest.module -eq 'large' -and $s.largest.peak_mb -eq 1784 -and $s.sum_peak_mb -eq 2084
  }
  Test-That 'each has its SPIR-V''s bytes, from either group' {
    $r.Json.embedded.largest.spirv_bytes -eq 4000 -and $r.Json.shaders.largest.spirv_bytes -eq 4000
  }
  Test-That 'a whole tree: as many measured as listed, in both groups' {
    $r.Json.embedded.listed -eq 3 -and $r.Json.shaders.listed -eq 2
  }
  Test-That 'the compiler and its version, as the configure found them' { $r.Json.compiler -eq 'Clang 18.1.3' }
  Test-That 'every module, the largest peak first' {
    (@($r.Json.embedded.modules | ForEach-Object { $_.module }) -join ' ') -eq 'large other small'
  }
  Test-That 'a file is named by its place in the tree' {
    $r.Json.embedded.largest.file -eq "$gfx/src/large.spv.cpp.cost"
  }
  Test-That 'no path of the machine is in the output: the build tree as it was given and nothing above it' {
    $r.Json.build_dir -eq 'many' -and -not $r.Text.Contains((Split-Path -Leaf $scratch))
  }

  Write-Host 'a tree that is not whole: the figures it has, a line that says so, and never exit 0'
  # The embedded modules listed, measured, the shaders listed, measured; null is no list at all. Then
  # what the line on stderr says of each, the first module by its name.
  $partial = [ordered]@{
    'no embedded module measured' = @('a b', '', 'a b', 'a b',
      'embedded has 2 of 2 listed not measured (a first)')
    'an embedded module missing' = @('a b', 'a', 'a b', 'a b',
      'embedded has 1 of 2 listed not measured (b first)')
    'no shader measured' = @('a b', 'a b', 'a b', '',
      'shaders has 2 of 2 listed not measured (a first)')
    'a shader missing' = @('a b', 'a b', 'a b c', 'a c',
      'shaders has 1 of 3 listed not measured (b first)')
    'a measurement the configure no longer lists' = @('a', 'a b', 'a b', 'a b',
      'embedded has 1 measured that the configure does not list (b first)')
    'as many as listed, and not the same ones' = @('a b', 'a c', 'a b', 'a b',
      'embedded has 1 of 2 listed not measured (b first)',
      'embedded has 1 measured that the configure does not list (c first)')
    'no list to hold it to' = @($null, 'a b', $null, 'a b',
      'embedded has no list to hold its 2 measured to', 'shaders has no list to hold its 2 measured to')
  }
  $n = 0
  foreach ($what in $partial.Keys) {
    $n++
    $p = $partial[$what]
    $names = @($p[0..3] | ForEach-Object { , @("$_".Split(' ', [StringSplitOptions]::RemoveEmptyEntries)) })
    foreach ($m in $names[1]) { Write-File "part$n" "$gfx/src/$m.spv.cpp.cost" "peak_mb 90`nseconds 0.1`n" }
    foreach ($m in $names[3]) { Write-File "part$n" "$gfx/$m.cost" "peak_mb 300`nseconds 0.1`n" }
    if ($null -ne $p[0]) { Write-File "part$n" 'shaders/embed.txt' ("ceiling_mb 1024`n" + (@($names[0] | ForEach-Object { "embed $_|a|b|c`n" }) -join '')) }
    if ($null -ne $p[2]) { Write-File "part$n" 'shaders/pool.txt' ("line_mb 1536`n" + (@($names[2] | ForEach-Object { "shader $_|FALSE|a|b`n" }) -join '')) }
    $r = Invoke-Tool @('-BuildDir', "part$n")
    Test-That "${what}: exit 1" {
      $r.Code -eq 1 -and $r.Error.Contains('is not whole') -and $r.Json.embedded.measured -eq $names[1].Count -and
      $r.Json.shaders.measured -eq $names[3].Count
    }
    # The count is the configure's list's, never the files found; null without a list, and not 0.
    Test-That "${what}: the embedded modules listed are the configure's" {
      $listed = $r.Json.embedded.listed
      $(if ($null -eq $p[0]) { $null -eq $listed } else { $null -ne $listed -and $listed -eq $names[0].Count })
    }
    Test-That "${what}: the shaders listed are the configure's" {
      $listed = $r.Json.shaders.listed
      $(if ($null -eq $p[2]) { $null -eq $listed } else { $null -ne $listed -and $listed -eq $names[2].Count })
    }
    Test-That "${what}: the line names the module and how many" {
      @($p[4..($p.Count - 1)] | Where-Object { -not $r.Error.Contains($_) }).Count -eq 0
    }
  }

  Write-Host 'none'
  Write-File 'none' 'CMakeCache.txt' ''
  $r = Invoke-Tool @('-BuildDir', 'none')
  Test-That 'a tree with no measurement: exit 1, a line that says so, no JSON' {
    $r.Code -eq 1 -and $r.Error.Contains('none holds no measurement') -and $r.Text -eq ''
  }
  $r = Invoke-Tool @('-BuildDir', 'absent')
  Test-That 'a directory that is not there: exit 2' { $r.Code -eq 2 -and $r.Error.Contains('absent is not a directory') }
  $r = Invoke-Tool @()
  Test-That 'no build tree given: exit 2' { $r.Code -eq 2 -and $r.Error.Contains('-BuildDir') }

  Write-Host 'two compiler files, as a tree has after its CMake changed'
  $file = 'CMakeCXXCompiler.cmake'
  foreach ($tree in 'same', 'differ') {
    Write-File $tree "$gfx/src/plain.spv.cpp.cost" "peak_mb 90`nseconds 0.1`n"
    Write-File $tree 'shaders/embed.txt' "embed plain|a|b|c`n"
    Write-File $tree 'shaders/pool.txt' "line_mb 1536`n"
    Write-File $tree "CMakeFiles/3.28.3/$file" "set(CMAKE_CXX_COMPILER_ID `"Clang`")`nset(CMAKE_CXX_COMPILER_VERSION `"18.1.3`")`n"
    $version = if ($tree -eq 'same') { '18.1.3' } else { '19.1.0' }
    Write-File $tree "CMakeFiles/3.31.0/$file" "set(CMAKE_CXX_COMPILER_ID `"Clang`")`nset(CMAKE_CXX_COMPILER_VERSION `"$version`")`n"
  }
  $r = Invoke-Tool @('-BuildDir', 'same')
  Test-That 'that agree: the one compiler' { $r.Code -eq 0 -and $r.Json.compiler -eq 'Clang 18.1.3' }
  $r = Invoke-Tool @('-BuildDir', 'differ')
  Test-That 'that disagree: refused with both named, and no figure beside a guess' {
    $r.Code -eq 1 -and $r.Text -eq '' -and $r.Error.Contains('Clang 18.1.3') -and $r.Error.Contains('Clang 19.1.0')
  }

  Write-Host 'a file that is not a measurement'
  $bad = [ordered]@{
    empty = ''; words = "peak_mb many`nseconds 1.0`n"; half = "peak_mb 90`n"; fraction = "peak_mb 90.5`nseconds 1.0`n"
    swapped = "seconds 1.0`npeak_mb 90`n"; trailing = "peak_mb 90`nseconds 1.0`npeak_mb 91`n"
    # What the meter writes when the system would not say the peak: a failure and no figure.
    zero = "peak_mb 0`nseconds 1.0`n"
  }
  foreach ($name in $bad.Keys) {
    Write-File "bad-$name" "$gfx/src/good.spv.cpp.cost" "peak_mb 90`nseconds 0.1`n"
    Write-File "bad-$name" "$gfx/src/$name.spv.cpp.cost" $bad[$name]
    $r = Invoke-Tool @('-BuildDir', "bad-$name")
    Test-That "${name}: refused by name, with no figure" {
      $r.Code -eq 1 -and $r.Error.Contains("$gfx/src/$name.spv.cpp.cost is not a measurement") -and $r.Text -eq ''
    }
  }
  Test-That 'no child was lost after the last check above' { $true }
} finally {
  Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "tools.embed_costs: $($failures.Count) of $checks check(s) failed" -ForegroundColor Red
  exit 1
}
Write-Host "tools.embed_costs: $checks check(s) passed"
exit 0
