#!/usr/bin/env pwsh
<#
.SYNOPSIS
  What a build tree's shaders cost its compilers in memory, read out of the measurements the build
  left: the largest and the sum, as JSON. Read-only (roadmap F40).

.DESCRIPTION
  tools/embed-costs.ps1 -BuildDir <build/preset> [-Modules]

  Every shader compile and every embedded module's C++ compile runs under tools/shader_meter, which
  writes `peak_mb` and `seconds` beside what it measured (docs/ci/what-to-run.md, "Embedded SPIR-V: a
  module a translation unit"). This reads them all and compiles nothing, so a container's build
  volume or a server's tree answers with one command. Two groups, never added together, because two
  compilers made them:

    embedded   `<stem>.spv.cpp.cost`: the C++ compiler over one module's bytes
    shaders    `<stem>.cost`: slangc over the shader itself (a compile the shader cache served
               carries the peak and the seconds of the compile that was stored)

  Each group has `measured` (how many files), `listed` (how many the configure listed in
  shaders/embed.txt and shaders/pool.txt; null without them), `largest` (module, peak_mb, seconds,
  spirv_bytes, and the file's path inside the build tree), `sum_peak_mb` and `sum_seconds`. A tree
  is whole when both groups have a list and measure exactly the modules on it. One that is not
  (built in part, or holding a file of a shader since removed) still prints what it has, says so on
  stderr and exits 1, because its largest and its sum are not the tree's. A tree configured at a new
  commit and not built yet still holds the older figures under the same names, which nothing here
  can tell: read a tree whose build has finished. -Modules adds `modules`, every one, the largest
  peak first. A peak is the compiler process's own: peak resident set on Linux, peak private commit
  on Windows. The sum is of peaks that need not coincide, so it bounds what a build holds at once
  and is not a measurement of it. `compiler` is the tree's C++ compiler and version, as the
  configure found them: quote it beside a peak, which means nothing without it.

  Files under the tree's Testing directory are fixtures of the tools' own tests and are not read.

  Exit codes: 0 every module the configure listed is measured, in both groups; 1 the tree is not
  whole (the JSON is printed), holds no measurement, names two compilers, or holds a file that is
  not a measurement, named (no JSON); 2 no -BuildDir or one that is not a directory. A parameter it
  does not have is PowerShell's own error, exit 1.
#>
[CmdletBinding()]
param([string]$BuildDir, [switch]$Modules)

$ErrorActionPreference = 'Stop'

function Stop-With([int]$code, [string]$why) {
  [Console]::Error.WriteLine("embed-costs: $why")
  exit $code
}

if (-not $BuildDir) { Stop-With 2 '-BuildDir <build/preset> is required' }
if (-not (Test-Path -LiteralPath $BuildDir -PathType Container)) { Stop-With 2 "$BuildDir is not a directory" }
$root = (Resolve-Path -LiteralPath $BuildDir).ProviderPath.TrimEnd('/', '\')
$invariant = [Globalization.CultureInfo]::InvariantCulture

# One measurement: the meter's two lines, and the cache's third where the compile was a cached one.
function Read-Cost([IO.FileInfo]$file, [string]$suffix) {
  $relative = $file.FullName.Substring($root.Length + 1).Replace('\', '/')
  $text = [IO.File]::ReadAllText($file.FullName)
  if ($text -cnotmatch '\Apeak_mb ([0-9]{1,9})\r?\nseconds ([0-9]{1,9}(?:\.[0-9]+)?)\r?\n(?:cache [^\r\n]+\r?\n)?\z') {
    Stop-With 1 "$relative is not a measurement (want 'peak_mb <whole MiB>' and 'seconds <seconds>', a line each)"
  }
  $peak = [int]$Matches[1]
  # The meter writes 0 when its memory query fails; no compiler runs in under half a MiB.
  if ($peak -eq 0) { Stop-With 1 "$relative is not a measurement (a peak of 0 is a memory query that failed)" }
  $seconds = [double]::Parse($Matches[2], $invariant)
  $module = $file.Name.Substring(0, $file.Name.Length - $suffix.Length)
  # The SPIR-V is beside the shader's measurement, and one directory up from the generated source's.
  $dir = if ($suffix -eq '.cost') { $file.DirectoryName } else { Split-Path -Parent $file.DirectoryName }
  $spirv = Join-Path $dir "$module.spv"
  [pscustomobject][ordered]@{
    module = $module; peak_mb = $peak; seconds = $seconds
    spirv_bytes = $(if (Test-Path -LiteralPath $spirv) { (Get-Item -LiteralPath $spirv).Length } else { $null })
    file = $relative
  }
}

# The modules the configure listed, by name (`<word> <module>|...`), or null without the list.
function Get-Listed([string]$name, [string]$word) {
  $path = Join-Path $root "shaders/$name"
  if (-not (Test-Path -LiteralPath $path)) { return $null }
  $names = @([IO.File]::ReadAllLines($path) | Where-Object { $_.StartsWith("$word ") } |
      ForEach-Object { $_.Substring($word.Length + 1).Split('|')[0] })
  return , $names
}

# Why a group is not whole, or nothing: the listed and the measured modules compared by name.
function Get-Lack([string]$group, [object[]]$costs, $listed) {
  if ($null -eq $listed) { return "$group has no list to hold its $($costs.Count) measured to" }
  $extra = [Collections.Generic.List[string]]::new([string[]]@($costs | ForEach-Object { $_.module }))
  $missing = @(foreach ($name in $listed) { if (-not $extra.Remove($name)) { $name } })
  if ($missing.Count) { "$group has $($missing.Count) of $($listed.Count) listed not measured ($($missing[0]) first)" }
  if ($extra.Count) { "$group has $($extra.Count) measured that the configure does not list ($($extra[0]) first)" }
}

function New-Group([object[]]$costs, $listed) {
  # The path settles a tie, so two reads of one tree print the same file.
  $sorted = @($costs | Sort-Object @{ Expression = 'peak_mb'; Descending = $true }, @{ Expression = 'file' })
  $sumMb = [long]0
  $sumSeconds = 0.0
  foreach ($c in $sorted) { $sumMb += $c.peak_mb; $sumSeconds += $c.seconds }
  $group = [ordered]@{
    measured = $sorted.Count; listed = $(if ($null -eq $listed) { $null } else { $listed.Count })
    largest = $(if ($sorted.Count) { $sorted[0] } else { $null })
    sum_peak_mb = $sumMb; sum_seconds = [Math]::Round($sumSeconds, 1)
  }
  if ($Modules) { $group.modules = $sorted }
  return $group
}

$files = @(Get-ChildItem -LiteralPath $root -Recurse -File -Force -Filter '*.cost' |
    Where-Object { -not $_.FullName.Substring($root.Length + 1).Replace('\', '/').StartsWith('Testing/') })
if ($files.Count -eq 0) {
  Stop-With 1 "$BuildDir holds no measurement (*.cost): build its shaders first, with tools/shader_meter's rows in the build"
}
$embedded = @($files | Where-Object { $_.Name.EndsWith('.spv.cpp.cost') } | ForEach-Object { Read-Cost $_ '.spv.cpp.cost' })
$shaders = @($files | Where-Object { -not $_.Name.EndsWith('.spv.cpp.cost') } | ForEach-Object { Read-Cost $_ '.cost' })

# One compiler, or none said. A tree whose CMake changed keeps a file for each CMake, and a copied
# tree's write times need not say which is current, so two that disagree are refused and not chosen from.
$compilers = @(foreach ($f in @(Get-ChildItem -Path (Join-Path $root 'CMakeFiles') -Recurse -Depth 1 -File -Filter 'CMakeCXXCompiler.cmake' -ErrorAction SilentlyContinue)) {
  $text = [IO.File]::ReadAllText($f.FullName)
  $id = [regex]::Match($text, 'set\(CMAKE_CXX_COMPILER_ID "([^"]+)"\)')
  $version = [regex]::Match($text, 'set\(CMAKE_CXX_COMPILER_VERSION "([^"]+)"\)')
  if ($id.Success -and $version.Success) { "$($id.Groups[1].Value) $($version.Groups[1].Value)" }
}) | Sort-Object -Unique
if (@($compilers).Count -gt 1) {
  Stop-With 1 "$BuildDir names more than one C++ compiler ($(@($compilers) -join ', ')) under CMakeFiles: remove the older CMake's directory there"
}
$compiler = @($compilers)[0]

$embeddedListed = Get-Listed 'embed.txt' 'embed'
$shadersListed = Get-Listed 'pool.txt' 'shader'
[ordered]@{
  tool = 'embed-costs'
  build_dir = $BuildDir
  compiler = $compiler
  embedded = (New-Group $embedded $embeddedListed)
  shaders = (New-Group $shaders $shadersListed)
} | ConvertTo-Json -Depth 5
$lacks = @(Get-Lack 'embedded' $embedded $embeddedListed) + @(Get-Lack 'shaders' $shaders $shadersListed)
if ($lacks.Count) { Stop-With 1 "$BuildDir is not whole: $($lacks -join '; ')" }
exit 0
