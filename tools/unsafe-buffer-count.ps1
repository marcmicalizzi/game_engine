#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Counts Clang's -Wunsafe-buffer-usage sites per module from a build log (docs/plan/08-toolchain.md
  section 8.1, roadmap T15).

.DESCRIPTION
  The warning names what no text lint can see: a pointer or a C array used as a buffer, where no
  bounds check looks. This tool builds nothing and changes no flag. It reads the log of a Clang
  build that had the warning on, and prints how many places each module holds, by what Clang calls
  them, and which modules hold none.

  Taking a log, in a build directory of its own and with the warnings not errors:

      cmake --preset linux-clang-debug -B <scratch> -DENGINE_WARNINGS_AS_ERRORS=OFF `
        "-DCMAKE_CXX_FLAGS=-Wunsafe-buffer-usage -Xclang -fsafe-buffer-usage-suggestions"
      cmake --build <scratch> > <log> 2>&1

  or, writing no object, every engine command of an existing directory's compile_commands.json with
  the two flags and -fsyntax-only added (the warning is the front end's). The compiler alone does not
  say which source its lines belong to, so whatever runs the commands takes each source outside
  tests/ and bench/ once and prints, before its command's output, the line Ninja would:

      Building CXX object <the entry's "output">

  A log with the warning and no such line of an engine source is refused, since every module without
  a site would read as never compiled. The second flag makes Clang name the variable a buffer is
  reached through, which is what tells a pointer from a C array; without it every subscript lands in
  the `unnamed` column.

  What is counted is a place in the source, once: a header's line reported by a hundred translation
  units is one. Kinds:

      arithmetic   pointer arithmetic (`p + i`, `++p`)
      pointer []   a subscript through a pointer variable or parameter
      array []     a subscript of a C-array variable, or of a reference to one
      unnamed []   a subscript of a member, an element or an expression's result, where Clang names
                   no variable and does not say which of the two it is
      other        any other message of the same warning (a later Clang's unsafe library calls)

  Only engine code is counted: core/, foundation/, domain/, systems/, apps/ and game/, without their
  tests/ and bench/ directories, and without third-party and generated code. A module is a directory
  whose CMakeLists.txt declares engine_module(...) or engine_app(...). A module with no site is
  listed as holding none only when the log shows a source of it compiled; one with no source of its
  own (headers read through the modules that include them) and one the log never compiled are listed
  apart, since for them no site is not a measurement. Of those holding none, the ones whose sources
  also include no other module's header with a site are named first: the warning is reported where a
  header is included, so only they build with it as an error as the tree stands. The rest are listed
  with the modules whose headers stop them. (Which source a line belongs to is read from the
  "Building CXX object" line above it, as Ninja prints a finished command's output.)

.EXAMPLE
  pwsh tools/unsafe-buffer-count.ps1 -Log build.log
  pwsh tools/unsafe-buffer-count.ps1 -Log build.log -Markdown
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Log,
  [string]$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path,
  # The table as Markdown, for the page that keeps it.
  [switch]$Markdown
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Log)) { Write-Host "unsafe-buffer-count: no log at $Log" -ForegroundColor Red; exit 2 }

$layers = @('core', 'foundation', 'domain', 'systems', 'apps', 'game')
$kinds = @('arithmetic', 'pointer', 'array', 'unnamed', 'other')

# The modules of the tree, and whether each compiles a source of its own.
$modules = [ordered]@{}
foreach ($layer in $layers) {
  $dir = Join-Path $Root $layer
  if (-not (Test-Path -LiteralPath $dir)) { continue }
  $lists = Get-ChildItem -LiteralPath $dir -Recurse -Filter CMakeLists.txt -File |
    Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' } | Sort-Object FullName
  foreach ($list in $lists) {
    if ((Get-Content -LiteralPath $list.FullName -Raw) -notmatch '(?m)^\s*engine_(module|app)\s*\(') { continue }
    $rel = ([IO.Path]::GetRelativePath($Root, $list.DirectoryName)) -replace '\\', '/'
    $own = @(Get-ChildItem -LiteralPath $list.DirectoryName -Recurse -Filter *.cpp -File |
      Where-Object { ($_.FullName.Substring($list.DirectoryName.Length)) -notmatch '[\\/](tests|bench|third_party)[\\/]' })
    $modules[$rel] = @{ HasSource = $own.Count -gt 0; Compiled = $false }
  }
}

# The module a repository-relative path is in: the deepest declared directory that holds it.
function Get-ModuleOf([string]$path) {
  for ($at = $path.LastIndexOf('/'); $at -gt 0; $at = $path.LastIndexOf('/', $at - 1)) {
    $dir = $path.Substring(0, $at)
    if ($modules.Contains($dir)) { return $dir }
  }
  return $null
}

# A path as the compiler printed it (absolute, or relative to the build directory and so climbing out
# of it: one that does not climb is generated code) as an engine source's path in the repository, or
# $null for everything that is not engine code. The directory names left out are read below a module's
# own, since foundation/bench is a module.
$enginePath = '^(' + ($layers -join '|') + ')/(?!(third_party|build|_deps)/)[^/]+/(?!(?:.*/)?(third_party|build|_deps|tests|bench)/)'
$rootSlash = ([IO.Path]::GetFullPath($Root) -replace '\\', '/').TrimEnd('/') + '/'
function Get-EnginePath([string]$printed) {
  $p = $printed -replace '\\', '/'
  if ($p.StartsWith($rootSlash)) { $p = $p.Substring($rootSlash.Length) }
  elseif ($p -match '^(?:\.\./)+(.*)$') { $p = $Matches[1] }
  else { return $null }
  if ($p -match $enginePath) { return $p }
  return $null
}

# Each site once: "path:line:col" and whether it is arithmetic, to the most a line said of it. A
# note's kind comes from the variable's warning above it, and a named one replaces `unnamed`.
$sites = @{}
# The module whose source is being compiled at this point of the log, and for each such module the
# other modules whose headers reported a site in it.
$compiling = $null
$includes = @{}
function Add-Site([string]$printed, [string]$at, [string]$kind) {
  $path = Get-EnginePath $printed
  if ($null -eq $path) { return }
  if ($script:compiling) {
    $of = Get-ModuleOf $path
    if ($of -and $of -ne $script:compiling) {
      if (-not $includes.ContainsKey($script:compiling)) { $includes[$script:compiling] = @{} }
      $includes[$script:compiling][$of] = $true
    }
  }
  $key = "${path}:$at|" + $(if ($kind -in @('arithmetic', 'other')) { $kind } else { 'subscript' })
  if (-not $sites.ContainsKey($key) -or $sites[$key].Kind -eq 'unnamed') { $sites[$key] = @{ Path = $path; Kind = $kind } }
}

$diagnostic = [regex]::new('^(.+?):(\d+:\d+): (warning|note|error|fatal error): (.*)$', [Text.RegularExpressions.RegexOptions]'CultureInvariant, Compiled')
$object = [regex]::new('Building CXX object (.+?)/CMakeFiles/\S+\.dir/(\S+)\.o(?:bj)?\s*$', [Text.RegularExpressions.RegexOptions]'CultureInvariant, Compiled')
$through = $null
$errors = 0
$warnings = 0
foreach ($line in [IO.File]::ReadLines((Resolve-Path -LiteralPath $Log).Path)) {
  $m = $diagnostic.Match($line)
  if (-not $m.Success) {
    $o = $object.Match($line)
    if ($o.Success) {
      $path = Get-EnginePath "../$($o.Groups[1].Value)/$($o.Groups[2].Value)"
      $module = if ($path) { Get-ModuleOf $path } else { $null }
      if ($module) { $modules[$module].Compiled = $true }
      $compiling = $module
    }
    continue
  }
  $file = $m.Groups[1].Value; $at = $m.Groups[2].Value; $text = $m.Groups[4].Value
  switch ($m.Groups[3].Value) {
    'note' {
      # The places a named variable is used at follow its warning, until the next warning.
      if ($null -eq $through) { break }
      if ($text -eq 'used in pointer arithmetic here') { Add-Site $file $at 'arithmetic' }
      elseif ($text -eq 'used in buffer access here') { Add-Site $file $at $through }
      break
    }
    'warning' {
      $through = $null
      if (-not $text.Contains('[-Wunsafe-buffer-usage')) { break }
      $warnings++
      if ($text -match 'is an unsafe pointer used for buffer access') { $through = 'pointer' }
      elseif ($text -match 'is an unsafe buffer that does not perform bounds checks') { $through = 'array' }
      elseif ($text -match '^unsafe pointer arithmetic') { Add-Site $file $at 'arithmetic' }
      elseif ($text -match '^unsafe buffer access') { Add-Site $file $at 'unnamed' }
      else { Add-Site $file $at 'other' }
      break
    }
    default { $through = $null; $errors++ }
  }
}
if ($errors -gt 0) {
  Write-Host "unsafe-buffer-count: the log holds $errors compile error(s), and a file that did not compile is not counted; mend the build and take the log again" -ForegroundColor Red
  exit 1
}

if ($warnings -gt 0 -and -not ($modules.Values | Where-Object { $_.Compiled })) {
  Write-Host 'unsafe-buffer-count: the log holds the warning and no "Building CXX object <output>" line of an engine source, so no module can be said to hold none; print that line before each command''s output (see the help) and take the log again' -ForegroundColor Red
  exit 1
}

$rows = @{}
$loose = 0
foreach ($site in $sites.Values) {
  $module = Get-ModuleOf $site.Path
  if (-not $module) { $loose++; continue }
  if (-not $rows.ContainsKey($module)) {
    $rows[$module] = @{ total = 0 }
    foreach ($k in $kinds) { $rows[$module][$k] = 0 }
  }
  $rows[$module][$site.Kind]++
  $rows[$module].total++
}
$free = @(); $held = @(); $headers = @(); $absent = @()
foreach ($name in $modules.Keys) {
  if ($rows.ContainsKey($name)) { continue }
  if ($modules[$name].Compiled) {
    if (-not $includes.ContainsKey($name)) { $free += $name; continue }
    $by = [string[]]@($includes[$name].Keys)
    [Array]::Sort($by, [StringComparer]::Ordinal)
    $held += "$name (by $($by -join ', '))"
  }
  elseif (-not $modules[$name].HasSource) { $headers += $name }
  else { $absent += $name }
}

# Fewest first, which is the order the warning can be taken up in; ties by name, ordinal, so the
# table is one text on every machine.
$order = [string[]]@($rows.Keys)
[Array]::Sort($order, [Comparison[string]] {
    param($a, $b)
    $d = $rows[$a].total - $rows[$b].total
    if ($d -ne 0) { return $d }
    return [string]::CompareOrdinal($a, $b)
  })
$sum = @{ total = 0 }
foreach ($k in $kinds) { $sum[$k] = 0 }
foreach ($r in $rows.Values) { $sum.total += $r.total; foreach ($k in $kinds) { $sum[$k] += $r[$k] } }

function Format-Row([string]$name, $row) {
  $cells = @($row.total) + @($kinds | ForEach-Object { $row[$_] })
  if ($Markdown) { return "| $name | " + ($cells -join ' | ') + ' |' }
  return ('{0,-34}' -f $name) + (($cells | ForEach-Object { '{0,12}' -f $_ }) -join '')
}
$heads = @('sites', 'arithmetic', 'pointer []', 'array []', 'unnamed []', 'other')
if ($Markdown) {
  Write-Output ('| Module | ' + ($heads -join ' | ') + ' |')
  Write-Output ('|---|' + (($heads | ForEach-Object { '---:' }) -join '|') + '|')
} else {
  Write-Output (('{0,-34}' -f 'module') + (($heads | ForEach-Object { '{0,12}' -f $_ }) -join ''))
}
foreach ($name in $order) { Write-Output (Format-Row $(if ($Markdown) { "``$name``" } else { $name }) $rows[$name]) }
Write-Output (Format-Row $(if ($Markdown) { '**all**' } else { 'all' }) $sum)
function Write-List([string]$what, [string[]]$names) {
  $shown = if ($names.Count -eq 0) { 'none' } elseif ($Markdown) { ($names | ForEach-Object { $_ -replace '[a-z]+/[\w/]+', '`$0`' }) -join ', ' } else { $names -join ', ' }
  Write-Output ''
  Write-Output "$what ($($names.Count)): $shown"
}
Write-List 'No site, and none in a header it includes' $free
Write-List 'No site, and held back by a header it includes' $held
Write-List 'No site, and no source of its own' $headers
Write-List 'Not in the log' $absent
if ($loose -gt 0) {
  Write-Output ''
  Write-Output "$loose site(s) in engine directories no module declares"
}
if ($warnings -eq 0) {
  Write-Host 'unsafe-buffer-count: the log holds no -Wunsafe-buffer-usage warning at all: was the flag on?' -ForegroundColor Red
  exit 1
}
exit 0
