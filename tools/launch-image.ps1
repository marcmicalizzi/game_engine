#!/usr/bin/env pwsh
<#
.SYNOPSIS
  What an executable's image holds, by section and by library, and what launching it costs from
  each volume (roadmap T308; docs/experiments/startup-trace-forest-2026-10-24.md, "What the image
  holds, and what a launch of it costs").

.DESCRIPTION
  contents -Image <exe> [-Map <file.map>] [-Top <n>]
    Reads the PE headers: each section's bytes in the file, and the headers and whatever follows the
    last section, so the rows add up to the file. With the linker's map of the same link it says
    whose the bytes are: the embedded shader modules first (`k_<module>_spirv`, one symbol a module,
    cmake/EmbedFile.cmake), the material resolve's among them summed, then every library. A symbol's
    bytes run to the next symbol's address, so the padding after it is counted with it; bytes no
    symbol covers (unwind tables, import tables) are a row of their own. The map is asked of the
    linker through its LINK environment variable, so no file of the tree changes for it. In a tree
    that is up to date (so that this is the build's one link, and nothing else writes the map):

      Remove-Item build/msvc-release/bin/engine-view.exe
      $env:LINK = "/MAP:$((Get-Location).Path)\build\msvc-release\engine-view.map"
      tools/dev.ps1 build -Preset msvc-release
      Remove-Item Env:LINK

    A map and an image of two different links are refused where their time stamps say so.

  launch -Image <exe> -At <name>=<folder>[,<name>=<folder>...] [-Launches <n>] [-Read <files>] [-Out <json>]
    Copies the executable and the libraries beside it into a new folder under each -At folder (one a
    volume) and launches each copy in turn, -Launches rounds, stopped before its load: the command
    line names a tunable that does not exist, so engine-view ends at the usage error with no window
    and no device, and still writes its startup trace. For each launch: the milliseconds the
    parent's process creation blocked, and the milliseconds from the launch to `main` out of the
    trace. A file's first launch from a folder is printed apart from the later ones, and every row
    carries the CPU's load just before it. -Read files are copied beside the executable and read
    once each, timed: what modules kept in files would cost on first use (the file cache holds a copy
    just written, so it is the cost of the open, the scan and the copy, not of a cold drive).
    -Out writes every launch as JSON. The copies are removed at the end.

  It changes no setting of the machine and asks for none.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory, Position = 0)][ValidateSet('contents', 'launch')][string]$Command,
  [Parameter(Mandatory)][string]$Image,
  [string]$Map = '',
  [ValidateRange(1, 1000)][int]$Top = 30,
  [string[]]$At = @(),
  [ValidateRange(2, 100)][int]$Launches = 6,
  [string[]]$Read = @(),
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
# One text on every machine (docs/ci/tool-output.md).
[cultureinfo]::CurrentCulture = [cultureinfo]::InvariantCulture
$Image = (Resolve-Path -LiteralPath $Image).ProviderPath

# The section table of a PE image: each section's name, and where its bytes lie in the file.
function Read-ImageSections([byte[]]$bytes) {
  $pe = if ($bytes.Length -ge 64 -and $bytes[0] -eq 0x4D -and $bytes[1] -eq 0x5A) { [BitConverter]::ToInt32($bytes, 0x3C) } else { -1 }
  if ($pe -le 0 -or $pe + 24 -gt $bytes.Length -or [BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550) { throw "launch-image: $Image is not a PE image" }
  $count = [BitConverter]::ToUInt16($bytes, $pe + 6)
  $table = $pe + 24 + [BitConverter]::ToUInt16($bytes, $pe + 20)
  if ($table + 40 * $count -gt $bytes.Length) { throw "launch-image: $Image is cut short in its section table" }
  $sections = @(for ($i = 0; $i -lt $count; $i++) {
      $s = $table + 40 * $i
      [pscustomobject]@{
        Name = [Text.Encoding]::ASCII.GetString($bytes, $s, 8).TrimEnd([char]0)
        Raw = [long][BitConverter]::ToUInt32($bytes, $s + 16); Offset = [long][BitConverter]::ToUInt32($bytes, $s + 20)
      } })
  [pscustomobject]@{ Stamp = [BitConverter]::ToUInt32($bytes, $pe + 8); Sections = $sections }
}

# Whose each section's bytes are, from the linker's map: a row a library with its bytes, and the
# embedded modules by name. A map names an address as <section>:<offset>, sections counted from 1.
function Read-MapOwners([string]$path, $sections) {
  $line = [regex]::new('^\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+(\S.*?)\s+[0-9a-fA-F]{16}\s+(?:[fi]\s+)*(\S.*?)\s*$', 'Compiled')
  $seen = New-Object 'System.Collections.Generic.Dictionary[long,string[]]'
  $stamp = $null
  foreach ($text in [IO.File]::ReadLines($path)) {
    if ($null -eq $stamp -and $text -match '^\s*Timestamp is ([0-9a-fA-F]{1,8})\b') { $stamp = [Convert]::ToUInt32($Matches[1], 16); continue }
    $m = $line.Match($text)
    if (-not $m.Success) { continue }
    $segment = [Convert]::ToInt32($m.Groups[1].Value, 16)
    if ($segment -lt 1 -or $segment -gt $sections.Count) { continue }   # 0: absolute, no bytes
    $key = ([long]$segment -shl 32) -bor [Convert]::ToInt64($m.Groups[2].Value, 16)
    # Two names of one address (a folded or an aliased function) are one run of bytes: the first's.
    if (-not $seen.ContainsKey($key)) { $seen[$key] = [string[]]@($m.Groups[3].Value, $m.Groups[4].Value) }
  }
  if ($seen.Count -eq 0) { throw "launch-image: $path holds no symbol: is it the linker's map?" }
  $keys = [long[]]@($seen.Keys)
  [Array]::Sort($keys)
  $libraries = @{}
  $modules = @{}
  $covered = [long]0
  for ($i = 0; $i -lt $keys.Length; $i++) {
    $segment = [int]($keys[$i] -shr 32)
    $from = $keys[$i] -band 0xFFFFFFFFL
    $raw = $sections[$segment - 1].Raw
    $next = if ($i + 1 -lt $keys.Length -and ($keys[$i + 1] -shr 32) -eq $segment) { $keys[$i + 1] -band 0xFFFFFFFFL } else { $raw }
    $size = [math]::Min($next, $raw) - $from   # past the file's bytes a section is zeroed memory
    if ($size -le 0) { continue }
    $covered += $size
    $name, $object = $seen[$keys[$i]]
    $colon = $object.LastIndexOf(':')
    $library = if ($colon -gt 0) { $object.Substring(0, $colon) } else { '(the executable''s own objects)' }
    $libraries[$library] = [long]$libraries[$library] + $size
    if ($name -match 'k_(\w+?)_spirv\b') { $modules[$Matches[1]] = [long]$modules[$Matches[1]] + $size }
  }
  [pscustomobject]@{ Stamp = $stamp; Libraries = $libraries; Modules = $modules; Covered = $covered }
}

function Write-Rows($table, [long]$whole, [int]$top) {
  $rows = @($table.GetEnumerator() | Sort-Object @{ Expression = 'Value'; Descending = $true }, @{ Expression = 'Key' })
  $rows | Select-Object -First $top | ForEach-Object { '{0,13:N0} {1,6:F1}%  {2}' -f $_.Value, (100.0 * $_.Value / $whole), $_.Key }
  if ($rows.Count -gt $top) {
    $rest = [long](($rows | Select-Object -Skip $top | Measure-Object Value -Sum).Sum)
    '{0,13:N0} {1,6:F1}%  ({2} more)' -f $rest, (100.0 * $rest / $whole), ($rows.Count - $top)
  }
}

function Show-Contents {
  $bytes = [IO.File]::ReadAllBytes($Image)
  $pe = Read-ImageSections $bytes
  $whole = [long]$bytes.Length
  $raw = [long](($pe.Sections | Measure-Object Raw -Sum).Sum)
  '{0}: {1:N0} bytes' -f (Split-Path $Image -Leaf), $whole
  ''
  '--- by section: bytes in the file, share'
  foreach ($s in $pe.Sections) { '{0,13:N0} {1,6:F1}%  {2}' -f $s.Raw, (100.0 * $s.Raw / $whole), $s.Name }
  '{0,13:N0} {1,6:F1}%  (headers and what follows the sections)' -f ($whole - $raw), (100.0 * ($whole - $raw) / $whole)
  if (-not $Map) { return }
  $owners = Read-MapOwners (Resolve-Path -LiteralPath $Map).ProviderPath $pe.Sections
  if ($null -ne $owners.Stamp -and $owners.Stamp -ne $pe.Stamp) {
    throw ('launch-image: the map is of another link (time stamp {0:x8}, the image''s {1:x8})' -f $owners.Stamp, $pe.Stamp)
  }
  $shaders = [long](($owners.Modules.Values | Measure-Object -Sum).Sum)
  $resolve = [long]0
  $resolves = 0
  foreach ($k in $owners.Modules.Keys) { if ($k -like 'visibility_resolve*') { $resolve += $owners.Modules[$k]; $resolves++ } }
  ''
  '--- embedded shader modules: bytes, share of the file'
  '{0,13:N0} {1,6:F1}%  all {2} modules' -f $shaders, (100.0 * $shaders / $whole), $owners.Modules.Count
  '{0,13:N0} {1,6:F1}%  the material resolve''s {2} (visibility_resolve*)' -f $resolve, (100.0 * $resolve / $whole), $resolves
  Write-Rows $owners.Modules $whole $Top
  ''
  '--- by library: bytes, share of the file'
  Write-Rows $owners.Libraries $whole $Top
  '{0,13:N0} {1,6:F1}%  (in a section, under no symbol)' -f ($raw - $owners.Covered), (100.0 * ($raw - $owners.Covered) / $whole)
}

# The CPU's load now, in percent, or null where the system does not say.
function Get-CpuLoad {
  if (-not $IsWindows) { return $null }
  try { $average = (Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average } catch { return $null }
  if ($null -eq $average) { $null } else { [double]$average }   # a null cast to a number would read 0%
}

# One launch, stopped before its load: the creation's milliseconds and `main`'s from the launch.
function Measure-Launch([string]$exe, [string]$trace) {
  $start = [Diagnostics.ProcessStartInfo]::new($exe)
  $start.UseShellExecute = $false
  $start.CreateNoWindow = $true
  $start.RedirectStandardOutput = $true
  $start.RedirectStandardError = $true
  foreach ($a in '--startup-trace', $trace, '--tunable', 'launch.image.stops.here=1') { $start.ArgumentList.Add($a) }
  $load = Get-CpuLoad
  $watch = [Diagnostics.Stopwatch]::StartNew()
  $process = [Diagnostics.Process]::Start($start)
  $created = $watch.Elapsed.TotalMilliseconds
  $output = $process.StandardOutput.ReadToEndAsync()
  $said = $process.StandardError.ReadToEnd()
  $process.WaitForExit()
  if (-not (Test-Path -LiteralPath $trace)) { throw "launch-image: $exe wrote no startup trace (exit $($process.ExitCode)): $said$($output.Result)" }
  $main = @((([IO.File]::ReadAllText($trace) | ConvertFrom-Json).traceEvents) | Where-Object { $_.ph -eq 'i' -and $_.name -ceq 'main' }) | Select-Object -First 1
  if ($null -eq $main) { throw "launch-image: $trace has no main milestone" }
  [pscustomobject]@{ CreateMs = [math]::Round($created, 1); MainMs = [math]::Round($main.ts / 1e3, 1); Cpu = $load }
}

function Get-Median([double[]]$v) {
  $s = @($v | Sort-Object)
  if ($s.Count % 2) { $s[($s.Count - 1) / 2] } else { ($s[$s.Count / 2 - 1] + $s[$s.Count / 2]) / 2 }
}

function Show-Launches {
  if ($At.Count -eq 0) { throw 'launch-image: launch needs -At <name>=<folder>, one a volume' }
  $places = @(foreach ($a in $At) {
      $name, $folder = $a -split '=', 2
      if (-not $name -or -not $folder -or -not (Test-Path -LiteralPath $folder -PathType Container)) { throw "launch-image: -At '$a' is not <name>=<an existing folder>" }
      [pscustomobject]@{ Name = $name; Folder = Join-Path (Resolve-Path -LiteralPath $folder).ProviderPath ('engine-launch-image-' + [guid]::NewGuid().ToString('N')) }
    })
  $runs = New-Object System.Collections.Generic.List[object]
  $reads = New-Object System.Collections.Generic.List[object]
  try {
    foreach ($p in $places) {
      New-Item -ItemType Directory -Path $p.Folder | Out-Null
      Copy-Item -LiteralPath $Image -Destination $p.Folder
      Get-ChildItem -LiteralPath (Split-Path $Image) -Filter '*.dll' -File | Copy-Item -Destination $p.Folder
      foreach ($f in $Read) { Copy-Item -LiteralPath $f -Destination $p.Folder }
    }
    # A round launches each copy once, so load that comes and goes falls on every volume alike.
    for ($i = 1; $i -le $Launches; $i++) {
      foreach ($p in $places) {
        $r = Measure-Launch (Join-Path $p.Folder (Split-Path $Image -Leaf)) (Join-Path $p.Folder "trace-$i.json")
        $runs.Add([pscustomobject]@{ at = $p.Name; launch = $i; create_ms = $r.CreateMs; main_ms = $r.MainMs; cpu_percent = $r.Cpu })
      }
    }
    foreach ($p in $places) {
      if (-not $Read.Count) { break }
      $total = [long]0
      $watch = [Diagnostics.Stopwatch]::StartNew()
      foreach ($f in $Read) { $total += [IO.File]::ReadAllBytes((Join-Path $p.Folder (Split-Path $f -Leaf))).LongLength }
      $reads.Add([pscustomobject]@{ at = $p.Name; files = $Read.Count; bytes = $total; ms = [math]::Round($watch.Elapsed.TotalMilliseconds, 1) })
    }
  }
  finally {
    foreach ($p in $places) {
      Remove-Item -Recurse -Force -LiteralPath $p.Folder -ErrorAction SilentlyContinue
      # A scanner may still hold the image: a copy left behind is said, never silent.
      if (Test-Path -LiteralPath $p.Folder) { Write-Warning "launch-image: $($p.Folder) could not be removed" }
    }
  }
  '{0}: {1:N0} bytes, {2} launches a place' -f (Split-Path $Image -Leaf), (Get-Item -LiteralPath $Image).Length, $Launches
  '--- ms: the parent''s creation, the launch to main; the CPU''s load before each'
  foreach ($p in $places) {
    $mine = @($runs | Where-Object { $_.at -ceq $p.Name })
    $later = @($mine | Select-Object -Skip 1)
    $loads = @($mine | Where-Object { $null -ne $_.cpu_percent } | ForEach-Object { $_.cpu_percent })
    '{0,-10} first launch   {1,8:F1} {2,8:F1}' -f $p.Name, $mine[0].create_ms, $mine[0].main_ms
    '{0,-10} later, median  {1,8:F1} {2,8:F1}   ({3:F1} to {4:F1}; {5:F1} to {6:F1})' -f $p.Name, (Get-Median $later.create_ms), (Get-Median $later.main_ms),
      ($later | Measure-Object create_ms -Minimum).Minimum, ($later | Measure-Object create_ms -Maximum).Maximum,
      ($later | Measure-Object main_ms -Minimum).Minimum, ($later | Measure-Object main_ms -Maximum).Maximum
    if ($loads.Count) { '{0,-10} CPU load       {1:F0}% to {2:F0}%' -f $p.Name, ($loads | Measure-Object -Minimum).Minimum, ($loads | Measure-Object -Maximum).Maximum }
    else { '{0,-10} CPU load       not read' -f $p.Name }
  }
  foreach ($r in $reads) { '{0,-10} read once      {1:F1} ms for {2} files, {3:N0} bytes' -f $r.at, $r.ms, $r.files, $r.bytes }
  if ($Out) {
    [ordered]@{ image = (Split-Path $Image -Leaf); bytes = (Get-Item -LiteralPath $Image).Length; launches = $runs.ToArray(); reads = $reads.ToArray() } |
      ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $Out
  }
}

if ($Command -eq 'contents') { Show-Contents } else { Show-Launches }
