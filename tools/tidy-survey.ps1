#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Counts clang-tidy's findings in a build's log, per check and per module (roadmap T16;
  docs/ci/clang-tidy.md, "The survey").

.DESCRIPTION
  Reads the log of a build configured with ENGINE_CLANG_TIDY=ON (plain text, or gzip when the
  name ends in .gz) and writes Markdown tables to stdout: the totals, the findings by check
  family and layer, by check, and by module with each module's largest checks.

  A header's finding is printed once for every translation unit that includes the header, so a
  finding is counted once per (file, line, column, check), whichever unit said it. A finding is
  the module's whose directory holds the file: the first two directories under the checkout
  (core/base, apps/engine_view). A line that names several checks (aliases of one finding) is
  counted under the first. Compiler diagnostics that tidy repeats (clang-diagnostic-*) are
  counted apart and left out of the tables.

  Read-only: it changes nothing and runs no build.

.PARAMETER Log
  The build's log.
.PARAMETER Root
  The checkout the log was built in, as the log's paths name it. Default: this checkout.
.PARAMETER Modules
  A modules.json (build/<preset>/modules.json). Given, the module table also lists the modules
  with no finding.
.PARAMETER Csv
  Also write every (module, check, count) row to this file.
.PARAMETER Top
  How many checks the by-check table lists before folding the rest into one row. Default 40.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Log,
  [string]$Root = (Split-Path -Parent $PSScriptRoot),
  [string]$Modules,
  [string]$Csv,
  [int]$Top = 40
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$rootPath = ([System.IO.Path]::GetFullPath($Root)).Replace('\', '/').TrimEnd('/') + '/'
$layers = @('core', 'foundation', 'domain', 'systems', 'apps', 'game')

$stream = [System.IO.File]::OpenRead((Resolve-Path -LiteralPath $Log).Path)
if ($Log -like '*.gz') {
  $stream = [System.IO.Compression.GZipStream]::new($stream, [System.IO.Compression.CompressionMode]::Decompress)
}
$reader = [System.IO.StreamReader]::new($stream)
$finding = [regex]::new('^(?<file>[^:\s][^:]*):(?<line>[0-9]+):(?<col>[0-9]+): (?:warning|error): .* \[(?<checks>[A-Za-z0-9.,_-]+)\]$',
  [System.Text.RegularExpressions.RegexOptions]::Compiled)

$seen = [System.Collections.Generic.HashSet[string]]::new()
$perCheck = @{}      # check -> count
$perModule = @{}     # module -> (check -> count)
$printed = 0
$compiler = 0
$outside = 0
try {
  while ($null -ne ($line = $reader.ReadLine())) {
    $m = $finding.Match($line)
    if (-not $m.Success) { continue }
    $check = ($m.Groups['checks'].Value -split ',')[0]
    if ($check -eq '-warnings-as-errors') { continue }
    $printed++
    $file = [System.IO.Path]::GetFullPath($m.Groups['file'].Value).Replace('\', '/')
    if (-not $seen.Add(('{0}:{1}:{2}:{3}' -f $file, $m.Groups['line'].Value, $m.Groups['col'].Value, $check))) { continue }
    if ($check -like 'clang-diagnostic-*') { $compiler++; continue }
    if (-not $file.StartsWith($rootPath)) { $outside++; continue }
    $parts = $file.Substring($rootPath.Length) -split '/'
    if ($parts.Count -lt 3 -or $layers -notcontains $parts[0]) { $outside++; continue }
    $module = "$($parts[0])/$($parts[1])"
    $perCheck[$check] = 1 + [int]$perCheck[$check]
    if (-not $perModule.ContainsKey($module)) { $perModule[$module] = @{} }
    $perModule[$module][$check] = 1 + [int]$perModule[$module][$check]
  }
}
finally {
  $reader.Dispose()
}

# The family is the check's name up to its first hyphen, except the two that have one inside.
function Get-Family([string]$check) {
  if ($check -like 'cppcoreguidelines-*') { return 'cppcoreguidelines' }
  return ($check -split '-')[0]
}

if ($Modules) {
  $graph = Get-Content -LiteralPath $Modules -Raw | ConvertFrom-Json
  foreach ($row in $graph.modules) {
    $path = [string]$row.path
    if ($path -and ($layers -contains ($path -split '/')[0]) -and -not $perModule.ContainsKey($path)) {
      $perModule[$path] = @{}
    }
  }
}

$total = 0
foreach ($count in $perCheck.Values) { $total += $count }
$out = [System.Collections.Generic.List[string]]::new()
$out.Add("Findings: $total distinct (file, line, column, check) in the six layer directories, over $($perCheck.Count) checks and $(@($perModule.Keys | Where-Object { $perModule[$_].Count -gt 0 }).Count) modules. The log printed $printed finding lines (a header's once for every unit that includes it). Left out: $compiler compiler diagnostics tidy repeated, $outside findings in files outside the layers.")
$out.Add('')

# By family and layer.
$families = @($perCheck.Keys | ForEach-Object { Get-Family $_ } | Sort-Object -Unique)
$out.Add('| Family | ' + ($layers -join ' | ') + ' | All |')
$out.Add('|---|' + ('---:|' * ($layers.Count + 1)))
$familyRows = foreach ($family in $families) {
  $cells = foreach ($layer in $layers) {
    $n = 0
    foreach ($module in $perModule.Keys) {
      if (($module -split '/')[0] -ne $layer) { continue }
      foreach ($check in $perModule[$module].Keys) {
        if ((Get-Family $check) -eq $family) { $n += $perModule[$module][$check] }
      }
    }
    $n
  }
  [pscustomobject]@{ Family = $family; Cells = $cells; All = ($cells | Measure-Object -Sum).Sum }
}
foreach ($row in ($familyRows | Sort-Object -Property @{ Expression = 'All'; Descending = $true }, Family)) {
  $out.Add("| $($row.Family) | " + ($row.Cells -join ' | ') + " | $($row.All) |")
}
$layerTotals = foreach ($i in 0..($layers.Count - 1)) { ($familyRows | ForEach-Object { $_.Cells[$i] } | Measure-Object -Sum).Sum }
$out.Add('| **all** | ' + ($layerTotals -join ' | ') + " | $total |")
$out.Add('')

# By check.
$out.Add('| Check | Findings | Modules |')
$out.Add('|---|---:|---:|')
$ordered = @($perCheck.GetEnumerator() | Sort-Object -Property @{ Expression = 'Value'; Descending = $true }, Name)
$shown = 0
$rest = 0
$restChecks = 0
foreach ($entry in $ordered) {
  if ($shown -lt $Top) {
    $in = @($perModule.Keys | Where-Object { $perModule[$_].ContainsKey($entry.Name) }).Count
    $out.Add("| ``$($entry.Name)`` | $($entry.Value) | $in |")
    $shown++
  }
  else { $rest += $entry.Value; $restChecks++ }
}
if ($restChecks -gt 0) { $out.Add("| the other $restChecks checks | $rest | |") }
$out.Add('')

# By module.
$out.Add('| Module | Findings | Checks | The largest |')
$out.Add('|---|---:|---:|---|')
$moduleRows = foreach ($module in $perModule.Keys) {
  $sum = 0
  foreach ($count in $perModule[$module].Values) { $sum += $count }
  [pscustomobject]@{ Module = $module; Layer = [array]::IndexOf($layers, ($module -split '/')[0]); Sum = $sum }
}
foreach ($row in ($moduleRows | Sort-Object -Property Layer, Module)) {
  $largest = @($perModule[$row.Module].GetEnumerator() |
    Sort-Object -Property @{ Expression = 'Value'; Descending = $true }, Name | Select-Object -First 3 |
    ForEach-Object { "``$($_.Name)`` $($_.Value)" }) -join ', '
  $out.Add("| ``$($row.Module)`` | $($row.Sum) | $($perModule[$row.Module].Count) | $largest |")
}
$out | Write-Output

if ($Csv) {
  $rows = foreach ($module in ($perModule.Keys | Sort-Object)) {
    foreach ($check in ($perModule[$module].Keys | Sort-Object)) {
      "$module,$check,$($perModule[$module][$check])"
    }
  }
  [System.IO.File]::WriteAllLines($Csv, [string[]](@('module,check,findings') + @($rows)))
}
