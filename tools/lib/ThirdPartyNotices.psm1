#requires -Version 7
<#
.SYNOPSIS
  The notices a package or an exported SDK carries, the engine's own and those of the third-party
  code its binaries hold: collected from a build's sources, or refused (roadmap T458;
  docs/ci/package-notices.md).

.DESCRIPTION
  tools/package-tests.ps1, tools/package-game.ps1 and tools/export-game-sdk.ps1 send binaries to
  other people, and the licences of what those binaries hold ask for their notice in what is sent.
  The three scripts need one rule, so it lives here once:

    Get-ThirdPartyNotices -Root <tree> -BuildDir <build/<preset>>
        everything there is to carry, found and not written
    Write-ThirdPartyNotices -Root <tree> -BuildDir <build/<preset>> -Destination <package folder>
        the tree's LICENSE and NOTICE, third_party/LICENSES.md, the licence files of every component
        it lists that this build fetched or the tree vendors, the notices of the works ported into
        engine sources, and third_party/licenses/index.json, which says what was carried and what
        was not. -Collected <what Get-ThirdPartyNotices returned> in place of -BuildDir
    Copy-ThirdPartyNotices -From <package folder> -Destination <package folder>
        the same files again, from a folder that has them (an exported game SDK has no build)
    Test-ThirdPartyNotices -Folder <package folder>
        what is missing from such a folder, as sentences

  **Every folder is the package's own top**, never the notices' place in it: where they sit is said
  below, once, and the script that writes them and the one that reads them back name no path.

  **Whole or not at all.** Everything is found before anything is written, and one fault throws with
  every fault named. A file that cannot be read throws too: nothing here turns a failed read into a
  shorter list. A destination that has any of these files is refused, so no call can write over a
  file of the tree.

  **Which components.** Every one the record lists, except one this build did not fetch. That is not
  a judgement: FetchContent writes FETCHCONTENT_SOURCE_DIR_<NAME> into CMakeCache.txt for each
  dependency a configure populates and unpacks it into <base>/<name>-src, and a component with
  neither was in no binary of this build (its capability is off). The index says so by name.

  The record is read by its tables' headings, never by the order of its sections.
#>

Set-StrictMode -Version Latest

Import-Module (Join-Path $PSScriptRoot 'LicenseCheck.psm1')

# Where the notices sit in a package, as in the tree: the engine's two files at the top, and the path
# NOTICE names for the rest.
$script:EngineFiles = @('LICENSE', 'NOTICE')
$script:Place = 'third_party'
$script:Listing = 'LICENSES.md'
$script:TextsDir = 'licenses'
$script:IndexName = 'index.json'
$script:InSourceName = 'notices-in-source.txt'

# A licence text by its file's name: LICENSE, LICENSE.txt, LICENSE-MIT, COPYING, NOTICE.txt,
# ThirdPartyNotices.txt, lua_LICENSE.txt. A script or a source of such a name is code.
$script:TextName = '^(licen[cs]es?|copying|copyright|unlicense|notices?|patents|third[-_. ]?party[-_. ]?(notices?|licen[cs]es?))([-_. ].*)?$|^[a-z0-9]+[-_.]licen[cs]e(\..+)?$'
$script:SourceExtensions = @('.c', '.cc', '.cpp', '.cxx', '.h', '.hh', '.hpp', '.hxx', '.inl', '.inc', '.ipp', '.m', '.mm')
$script:NotTextExtensions = $script:SourceExtensions + @('.py', '.js', '.ts', '.cs', '.go', '.rs', '.java', '.lua', '.luau', '.sh',
  '.ps1', '.bat', '.cmd', '.cmake', '.in', '.json', '.yml', '.yaml', '.xml', '.toml', '.png', '.jpg', '.svg')

# The sentence each licence that asks for its notice opens its grant with, by which a notice kept in
# a source's own comment is found.
$script:Grant = [regex]::new('Permission is hereby granted|Permission to use, copy, modify|Redistribution and use in|This software is provided ''as-is''',
  [System.Text.RegularExpressions.RegexOptions]'IgnoreCase, CultureInvariant, Compiled')

function Test-TextName([string]$Name) {
  return $Name -match $script:TextName -and [IO.Path]::GetExtension($Name) -notin $script:NotTextExtensions
}

# A file's text; Latin-1 where it is not UTF-8, since a notice is carried as it was written.
function Read-SourceText([string]$Path) {
  $text = [IO.File]::ReadAllText($Path)
  if ($text.Contains([char]0xFFFD)) { $text = [IO.File]::ReadAllText($Path, [Text.Encoding]::Latin1) }
  return $text.Replace("`r`n", "`n")
}

<#
  The comments of a C-family source that hold a licence's grant, whole and as written: a run of `//`
  lines, or a `/* */`. A `/* */` with no copyright line of its own takes the comments directly
  before it, where such a file keeps the line.
#>
function Get-NoticeComments {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyString()] [string]$Text)
  $ordinal = [StringComparison]::Ordinal
  $out = New-Object System.Collections.Generic.List[string]
  $lineStart = { param([int]$at) if ($at -le 0) { 0 } else { $Text.LastIndexOf([char]"`n", $at - 1) + 1 } }
  $lineEnd = { param([int]$at) $e = $Text.IndexOf([char]"`n", $at); if ($e -lt 0) { $Text.Length } else { $e } }
  $done = 0
  foreach ($m in $script:Grant.Matches($Text)) {
    if ($m.Index -lt $done) { continue }
    $begin = & $lineStart $m.Index
    $end = & $lineEnd $m.Index
    if ($Text.Substring($begin, $end - $begin) -match '^\s*//') {
      # Up over blank lines while a comment stands above them, down only through comment lines.
      $probe = $begin
      while ($probe -gt 0) {
        $previous = & $lineStart ($probe - 1)
        $line = $Text.Substring($previous, $probe - 1 - $previous)
        if ($line -match '^\s*//') { $begin = $previous } elseif ($line.Trim()) { break }
        $probe = $previous
      }
      while ($end -lt $Text.Length) {
        $next = & $lineEnd ($end + 1)
        if ($Text.Substring($end + 1, $next - $end - 1) -notmatch '^\s*//') { break }
        $end = $next
      }
    }
    else {
      $begin = $Text.LastIndexOf('/*', $m.Index, $ordinal)
      if ($begin -lt 0 -or $Text.LastIndexOf('*/', $m.Index, $ordinal) -gt $begin) { continue }  # not in a comment
      $close = $Text.IndexOf('*/', $m.Index, $ordinal)
      $end = if ($close -lt 0) { $Text.Length } else { $close + 2 }
      while ($Text.Substring($begin, $end - $begin) -notmatch 'copyright') {
        $k = $begin - 1
        while ($k -ge 0 -and [char]::IsWhiteSpace($Text[$k])) { $k-- }
        if ($k -lt 3 -or $Text[$k] -ne [char]'/' -or $Text[$k - 1] -ne [char]'*') { break }
        $open = $Text.LastIndexOf('/*', $k - 2, $ordinal)
        if ($open -lt 0) { break }
        $begin = $open
      }
    }
    $out.Add($Text.Substring($begin, $end - $begin))
    $done = $end
  }
  return , $out.ToArray()
}

# Every file under a directory, `.git` and links aside.
function Get-FilesUnder([string]$Dir) {
  $out = New-Object System.Collections.Generic.List[string]
  $pending = New-Object System.Collections.Generic.Stack[string]
  $pending.Push($Dir)
  while ($pending.Count -gt 0) {
    $current = $pending.Pop()
    foreach ($file in [IO.Directory]::EnumerateFiles($current)) { $out.Add($file) }
    foreach ($sub in [IO.Directory]::EnumerateDirectories($current)) {
      if ([IO.Path]::GetFileName($sub) -eq '.git') { continue }
      if (([IO.File]::GetAttributes($sub) -band [IO.FileAttributes]::ReparsePoint) -ne 0) { continue }
      $pending.Push($sub)
    }
  }
  $out.Sort([StringComparer]::Ordinal)
  return , $out.ToArray()
}

function Get-FolderName([string]$Name) { return ($Name.ToLowerInvariant() -replace '[^a-z0-9._-]+', '_').Trim('_', '.') }

function Get-Backticked([string]$Cell) { return @([regex]::Matches($Cell, '`([^`]+)`') | ForEach-Object { $_.Groups[1].Value }) }

<#
  What the record asks a package to carry, before any source is looked at. Returns @{ Components;
  Ported; Problems }: a component is its Component, License, Line, Folder (its name in the package),
  Checkout (the FetchContent or vendored name its sources are under), Shared (the checkout is another
  row's) and Named (the licence files its License cell names); a ported work its Component, License,
  Line, Folder and Paths.
#>
function Read-NoticePlan {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root)
  $ErrorActionPreference = 'Stop'
  $problems = New-Object System.Collections.Generic.List[string]
  $components = New-Object System.Collections.Generic.List[object]
  $ported = [ordered]@{}
  $record = Join-Path $Root "third_party/$script:Listing"
  if (-not (Test-Path -LiteralPath $record -PathType Leaf)) {
    $problems.Add("no third_party/$script:Listing in ${Root}: nothing says what the package holds")
    return @{ Components = @(); Ported = @(); Problems = $problems.ToArray() }
  }
  $lines = [IO.File]::ReadAllLines($record)
  $rows = @(Read-LicenseRecord -Path $record)
  if ($rows.Count -eq 0) { $problems.Add("third_party/$script:Listing lists no component") }
  foreach ($row in $rows) {
    $at = "third_party/${script:Listing}:$($row.Line): $($row.Component)"
    $named = @(Get-Backticked $row.License | Where-Object { Test-TextName ([IO.Path]::GetFileName($_)) })
    $entry = @{ Component = $row.Component; License = $row.License; Line = $row.Line; Named = $named }
    if ($row.DeclaredAs.Count -gt 0) {
      foreach ($name in $row.DeclaredAs) {
        $components.Add([pscustomobject]($entry + @{ Folder = (Get-FolderName $name); Checkout = $name.ToLowerInvariant(); Shared = $false }))
      }
    }
    elseif ($lines[$row.Line - 1] -match '\bthe ([A-Za-z0-9_\-]+) row''s checkout\s*\|\s*$') {
      $components.Add([pscustomobject]($entry + @{ Folder = (Get-FolderName $row.Component); Checkout = $Matches[1].ToLowerInvariant(); Shared = $true }))
    }
    else { $problems.Add("$at names neither what it is declared as nor whose checkout it comes in (the last column)") }
  }
  $own = @($components | Where-Object { -not $_.Shared } | ForEach-Object { $_.Checkout })
  foreach ($c in $components) {
    if ($c.Shared -and $c.Checkout -notin $own) { $problems.Add("third_party/${script:Listing}:$($c.Line): $($c.Component) comes in the checkout of ``$($c.Checkout)``, which no row is declared as") }
  }

  # The works ported into engine sources, whose notice stands in the source (roadmap T86).
  $inSection = $false
  for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match '^##\s') { $inSection = $lines[$i] -match '^##\s+Ported, not vendored\s*$'; continue }
    if (-not $inSection -or $lines[$i] -notmatch '^\|' -or $lines[$i] -match '^\|\s*(-|Work\s*\|)') { continue }
    $cells = @($lines[$i].Trim().Trim('|') -split '\|' | ForEach-Object { $_.Trim() })
    $paths = @(Get-Backticked $cells[-1] | Where-Object { $_ -match '/' })
    $work = ($cells[0] -replace '\s*\(.*$', '').Trim()
    if ($paths.Count -eq 0 -or -not $work -or $cells.Count -lt 5) {
      $problems.Add("third_party/${script:Listing}:$($i + 1): a ported work's row that names no work, or no file it was ported into")
      continue
    }
    $folder = Get-FolderName $work
    if (-not $ported.Contains($folder)) {
      $ported[$folder] = [pscustomobject]@{ Component = $work; License = $cells[2]; Line = $i + 1; Folder = $folder; Paths = (New-Object System.Collections.Generic.List[string]) }
    }
    foreach ($p in $paths) { if (-not $ported[$folder].Paths.Contains($p)) { $ported[$folder].Paths.Add($p) } }
  }

  $taken = @{}
  foreach ($c in $components.ToArray() + @($ported.Values)) {
    if (-not $c.Folder) { $problems.Add("third_party/${script:Listing}:$($c.Line): $($c.Component) gives no folder name"); continue }
    if ($taken.ContainsKey($c.Folder)) { $problems.Add("third_party/${script:Listing}:$($c.Line): $($c.Component) and $($taken[$c.Folder]) would share the folder $($c.Folder)") }
    $taken[$c.Folder] = $c.Component
  }
  return @{ Components = $components.ToArray(); Ported = @($ported.Values); Problems = $problems.ToArray() }
}

<#
  What a build fetched, from its CMakeCache.txt and its dependency folder: a table of name (lower
  case) to source directory. A build whose sources came from the Linux container's shared fetch cache
  records neither (tools/ci/fetch-cache.cmake removes the entries again), so it throws.
#>
function Get-FetchedSources {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$BuildDir)
  $ErrorActionPreference = 'Stop'
  $cache = Join-Path $BuildDir 'CMakeCache.txt'
  if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) { throw "no $cache, which says what the build fetched" }
  $base = Join-Path $BuildDir '_deps'
  $keys = @{}
  foreach ($line in [IO.File]::ReadAllLines($cache)) {
    if ($line -match '^ENGINE_FETCH_CACHE(:\w+)?=\s*\S') { throw "$BuildDir took its dependencies from the shared fetch cache and does not say where they are; package from a build that fetched its own" }
    if ($line -match '^FETCHCONTENT_BASE_DIR(?::\w+)?=(.+)$') { $base = $Matches[1].Trim() }
    elseif ($line -match '^FETCHCONTENT_SOURCE_DIR_([A-Za-z0-9_\-]+)(?::\w+)?=(.*)$') { $keys[$Matches[1].ToLowerInvariant()] = $Matches[2].Trim() }
  }
  $sources = @{}
  if (Test-Path -LiteralPath $base -PathType Container) {
    foreach ($dir in [IO.Directory]::EnumerateDirectories($base, '*-src')) {
      $sources[([IO.Path]::GetFileName($dir) -replace '-src$', '').ToLowerInvariant()] = $dir
    }
  }
  foreach ($name in $keys.Keys) {
    if ($keys[$name]) { $sources[$name] = $keys[$name] }
    elseif (-not $sources.ContainsKey($name)) { $sources[$name] = Join-Path $base "$name-src" }
  }
  return $sources
}

# A component's texts out of its sources: @{ Files = [@{ Rel; Source }]; InSource; Problems }.
function Get-ComponentTexts([object]$Component, [string]$Dir) {
  $problems = New-Object System.Collections.Generic.List[string]
  $files = New-Object System.Collections.Generic.List[object]
  $all = @()
  if (-not $Component.Shared) { $all = Get-FilesUnder $Dir }
  $add = {
    param([string]$path)
    $rel = [IO.Path]::GetRelativePath($Dir, $path).Replace('\', '/')
    if (@($files | Where-Object { $_.Rel -eq $rel }).Count -gt 0) { return }
    if ((Get-Item -LiteralPath $path -Force).Length -eq 0) { $problems.Add("$($Component.Component): $path is empty"); return }
    $files.Add([pscustomobject]@{ Rel = $rel; Source = $path })
  }
  foreach ($name in $Component.Named) {
    $path = Join-Path $Dir $name
    if (Test-Path -LiteralPath $path -PathType Leaf) { & $add $path }
    else { $problems.Add("$($Component.Component): no $name in $Dir, the licence file its row names") }
  }
  if ($Component.Shared -and $Component.Named.Count -eq 0) {
    # Another row's checkout, and no file of its own named in it: the licence files at its top.
    foreach ($path in [IO.Directory]::EnumerateFiles($Dir)) { if (Test-TextName ([IO.Path]::GetFileName($path))) { & $add $path } }
  }
  $seen = @{}
  $inSource = New-Object System.Text.StringBuilder
  foreach ($path in $all) {
    $rel = [IO.Path]::GetRelativePath($Dir, $path).Replace('\', '/')
    $extension = [IO.Path]::GetExtension($path)
    if ((Test-TextName ([IO.Path]::GetFileName($path))) -or ($rel -match '(^|/)licen[cs]es/[^/]+$' -and $extension -notin $script:NotTextExtensions)) { & $add $path; continue }
    if ($extension -notin $script:SourceExtensions) { continue }
    $text = Read-SourceText $path
    if (-not $script:Grant.IsMatch($text)) { continue }
    foreach ($comment in (Get-NoticeComments $text)) {
      $key = ($comment -replace '[\s*/]+', ' ').Trim()
      if ($seen.ContainsKey($key)) { continue }
      $seen[$key] = $true
      [void]$inSource.Append("From ${rel}:`n`n$comment`n`n")
    }
  }

  # The texts against the row: each licence that applies ("A plus B") by its own wording. A row that
  # is public domain and nothing else owes no text (SQLite's archive holds none).
  $free = (@(Get-LicenseFamilies $Component.License) -join ',') -eq 'public-domain'
  $body = $inSource.ToString() + "`n" + (@($files | ForEach-Object { Read-SourceText $_.Source }) -join "`n")
  if ($files.Count -eq 0 -and $inSource.Length -eq 0) {
    if (-not $free) { $problems.Add("$($Component.Component): no licence text in $Dir (looked for LICENSE, COPYING, NOTICE and their kin, and for a notice in a source's comment)") }
  }
  elseif (-not $free) {
    $found = @(Get-LicenseFamilies -File $body)
    foreach ($part in ($Component.License -csplit '\bplus\b|\bAND\b')) {
      $wanted = @(Get-LicenseFamilies $part)
      if ($wanted.Count -gt 0 -and @($wanted | Where-Object { $_ -in $found }).Count -eq 0) {
        $problems.Add("$($Component.Component): its row says $($wanted -join ' or '), and no text of it is in $Dir")
      }
    }
  }
  return @{ Files = $files.ToArray(); InSource = $inSource.ToString(); Problems = $problems.ToArray() }
}

<#
  Everything of other people's that a package of this build carries, found and not written, or a
  throw that names every fault. An entry is its Component, Folder, License, State (`carried`,
  `not_in_this_build` or `public_domain`), Files and InSource, the notices found in sources' comments.
#>
function Get-ThirdPartyNotices {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root, [Parameter(Mandatory)] [string]$BuildDir)
  $ErrorActionPreference = 'Stop'
  $problems = New-Object System.Collections.Generic.List[string]
  $entries = New-Object System.Collections.Generic.List[object]
  foreach ($p in (Get-EngineFileProblems $Root)) { $problems.Add($p) }
  $plan = Read-NoticePlan -Root $Root
  foreach ($p in $plan.Problems) { $problems.Add($p) }
  if ($plan.Components.Count -eq 0) { Assert-NoProblem $problems.ToArray() $script:Incomplete }

  $sources = Get-FetchedSources -BuildDir $BuildDir
  foreach ($dir in [IO.Directory]::EnumerateDirectories((Join-Path $Root 'third_party'))) { $sources[[IO.Path]::GetFileName($dir).ToLowerInvariant()] = $dir }
  $listed = @($plan.Components | Where-Object { -not $_.Shared } | ForEach-Object { $_.Checkout })
  foreach ($name in @($sources.Keys | Sort-Object)) {
    if ($name -notin $listed) { $problems.Add("$name is on disk at $($sources[$name]), and third_party/$script:Listing does not list it: add its row, or delete the folder if nothing declares it any more") }
  }

  $carried = 0
  foreach ($c in $plan.Components) {
    $entry = [ordered]@{ Component = $c.Component; Folder = $c.Folder; License = $c.License; State = 'not_in_this_build'; Files = @(); InSource = '' }
    if ($sources.ContainsKey($c.Checkout)) {
      $dir = $sources[$c.Checkout]
      if (-not (Test-Path -LiteralPath $dir -PathType Container)) {
        $problems.Add("$($c.Component): this build fetched it and its sources are not at $dir, where its licence text would be")
        continue
      }
      $texts = Get-ComponentTexts $c $dir
      foreach ($p in $texts.Problems) { $problems.Add($p) }
      $entry.Files = $texts.Files
      $entry.InSource = $texts.InSource
      $entry.State = if ($texts.Files.Count -gt 0 -or $texts.InSource) { 'carried' } else { 'public_domain' }
      $carried++
    }
    $entries.Add([pscustomobject]$entry)
  }
  if ($carried -eq 0) { $problems.Add("none of the $($plan.Components.Count) listed components was found in $BuildDir or under third_party/: a build always fetches some, so this one could not be read") }

  foreach ($w in $plan.Ported) {
    $text = New-Object System.Text.StringBuilder
    foreach ($rel in $w.Paths) {
      $path = Join-Path $Root $rel
      $comments = @()
      if (Test-Path -LiteralPath $path -PathType Leaf) { $comments = Get-NoticeComments (Read-SourceText $path) }
      if ($comments.Count -eq 0) { $problems.Add("$($w.Component): no notice in $path, the file it was ported into") }
      foreach ($comment in $comments) { [void]$text.Append("From ${rel}:`n`n$comment`n`n") }
    }
    $entries.Add([pscustomobject]@{ Component = $w.Component; Folder = $w.Folder; License = $w.License; State = 'carried'; Files = @(); InSource = $text.ToString() })
  }
  Assert-NoProblem $problems.ToArray() $script:Incomplete
  return , $entries.ToArray()
}

# The engine's own licence and notice, which are as much a package's as anyone else's.
function Get-EngineFileProblems([string]$Folder) {
  foreach ($name in $script:EngineFiles) {
    $path = Join-Path $Folder $name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or [IO.FileInfo]::new($path).Length -eq 0) { "the engine's own ${name}: $path is missing or empty" }
  }
}

$script:Incomplete = 'the third-party notices are not complete'

function Assert-NoProblem([object[]]$Problems, [string]$What) {
  if ($Problems.Count -eq 0) { return }
  throw "$What ($($Problems.Count) fault(s); docs/ci/package-notices.md):`n  - $($Problems -join "`n  - ")"
}

function Assert-NoNoticesYet([string]$Folder) {
  foreach ($name in $script:EngineFiles + $script:Place) {
    $path = Join-Path $Folder $name
    if (Test-Path -LiteralPath $path) { throw "$path exists: notices are written over nothing" }
  }
}

# What a package's notices came to, for the caller's own manifest: Files are relative to the package.
function Get-NoticeSummary([string]$Folder) {
  $index = [IO.File]::ReadAllText((Join-Path $Folder "$script:Place/$script:TextsDir/$script:IndexName")) | ConvertFrom-Json -Depth 16
  $files = @($script:EngineFiles | ForEach-Object { Join-Path $Folder $_ }) + (Get-FilesUnder (Join-Path $Folder $script:Place))
  return [pscustomobject]@{
    Place = $script:Place
    Carried = @($index.components | Where-Object { $_.state -eq 'carried' }).Count
    NotInBuild = @($index.components | Where-Object { $_.state -eq 'not_in_this_build' } | ForEach-Object { $_.component })
    Files = @($files | ForEach-Object { [IO.Path]::GetRelativePath($Folder, $_).Replace('\', '/') })
    Bytes = [long](@($files | ForEach-Object { [IO.FileInfo]::new($_).Length }) | Measure-Object -Sum).Sum
  }
}

function Write-ThirdPartyNotices {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root, [Parameter(Mandatory, ParameterSetName = 'Build')] [string]$BuildDir,
        [Parameter(Mandatory, ParameterSetName = 'Collected')] [object[]]$Collected, [Parameter(Mandatory)] [string]$Destination)
  $ErrorActionPreference = 'Stop'
  Assert-NoNoticesYet $Destination
  if ($PSCmdlet.ParameterSetName -eq 'Build') { $Collected = Get-ThirdPartyNotices -Root $Root -BuildDir $BuildDir }
  $utf8 = New-Object System.Text.UTF8Encoding($false)
  $texts = Join-Path $Destination "$script:Place/$script:TextsDir"
  [void][IO.Directory]::CreateDirectory($texts)
  foreach ($name in $script:EngineFiles + "$script:Place/$script:Listing") { [IO.File]::Copy((Join-Path $Root $name), (Join-Path $Destination $name)) }
  $index = New-Object System.Collections.Generic.List[object]
  foreach ($e in $Collected) {
    $names = New-Object System.Collections.Generic.List[string]
    foreach ($f in $e.Files) {
      $target = Join-Path $texts "$($e.Folder)/$($f.Rel)"
      [void][IO.Directory]::CreateDirectory((Split-Path $target -Parent))
      [IO.File]::Copy($f.Source, $target)
      $names.Add("$($e.Folder)/$($f.Rel)")
    }
    if ($e.InSource) {
      [void][IO.Directory]::CreateDirectory((Join-Path $texts $e.Folder))
      [IO.File]::WriteAllText((Join-Path $texts "$($e.Folder)/$script:InSourceName"), $e.InSource, $utf8)
      $names.Add("$($e.Folder)/$script:InSourceName")
    }
    $index.Add([ordered]@{ component = $e.Component; license = $e.License; state = $e.State; files = $names.ToArray() })
  }
  $json = [ordered]@{ format = 'engine.third_party.notices'; version = 1; components = $index.ToArray() } | ConvertTo-Json -Depth 8
  [IO.File]::WriteAllText((Join-Path $texts $script:IndexName), $json, $utf8)
  Assert-NoProblem @(Test-ThirdPartyNotices -Folder $Destination) 'the third-party notices were not written whole'
  return Get-NoticeSummary $Destination
}

function Copy-ThirdPartyNotices {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$From, [Parameter(Mandatory)] [string]$Destination)
  $ErrorActionPreference = 'Stop'
  Assert-NoNoticesYet $Destination
  Assert-NoProblem @(Test-ThirdPartyNotices -Folder $From) "$From does not hold the third-party notices"
  [void][IO.Directory]::CreateDirectory((Join-Path $Destination $script:Place))
  foreach ($name in $script:EngineFiles + "$script:Place/$script:Listing") { [IO.File]::Copy((Join-Path $From $name), (Join-Path $Destination $name)) }
  Copy-Item -LiteralPath (Join-Path $From "$script:Place/$script:TextsDir") -Destination (Join-Path $Destination $script:Place) -Recurse
  Assert-NoProblem @(Test-ThirdPartyNotices -Folder $Destination) 'the third-party notices were not copied whole'
  return Get-NoticeSummary $Destination
}

function Test-ThirdPartyNotices {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Folder)
  $ErrorActionPreference = 'Stop'
  $problems = New-Object System.Collections.Generic.List[string]
  foreach ($p in (Get-EngineFileProblems $Folder)) { $problems.Add($p) }
  $listing = Join-Path $Folder "$script:Place/$script:Listing"
  $indexPath = Join-Path $Folder "$script:Place/$script:TextsDir/$script:IndexName"
  foreach ($path in @($listing, $indexPath)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { $problems.Add("no $path") }
  }
  if ($problems.Count -gt 0) { return $problems.ToArray() }
  $index = [IO.File]::ReadAllText($indexPath) | ConvertFrom-Json -Depth 16 -AsHashtable
  if ($index['format'] -ne 'engine.third_party.notices' -or $index['version'] -ne 1) { return "$indexPath is not an engine.third_party.notices 1" }
  $components = @($index['components'])
  $named = @($components | ForEach-Object { $_['component'] })
  # The listing sits in a package where it sits in the tree, so the one reader reads both, and a
  # ported work is asked for as a component is.
  $plan = Read-NoticePlan -Root $Folder
  foreach ($p in $plan.Problems) { $problems.Add($p) }
  foreach ($work in $plan.Components + $plan.Ported) {
    if ($work.Component -notin $named) { $problems.Add("$($work.Component): $script:Listing lists it and $script:IndexName does not") }
  }
  foreach ($c in $components) {
    $files = @($c['files'])
    if ($c['state'] -notin 'carried', 'not_in_this_build', 'public_domain') { $problems.Add("$($c['component']): $script:IndexName gives it the state '$($c['state'])'") }
    if ($c['state'] -eq 'carried' -and $files.Count -eq 0) { $problems.Add("$($c['component']): said to be carried, with no file") }
    foreach ($rel in $files) {
      $path = Join-Path $Folder "$script:Place/$script:TextsDir/$rel"
      if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or [IO.FileInfo]::new($path).Length -eq 0) { $problems.Add("$($c['component']): $path is missing or empty") }
    }
  }
  return $problems.ToArray()
}

Export-ModuleMember -Function Get-NoticeComments, Read-NoticePlan, Get-FetchedSources, Get-ThirdPartyNotices,
  Write-ThirdPartyNotices, Copy-ThirdPartyNotices, Test-ThirdPartyNotices
