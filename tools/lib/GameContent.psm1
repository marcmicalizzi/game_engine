#requires -Version 7
<#
.SYNOPSIS
  What a scene is made of, for the tools that ship one: tools/package-game.ps1 (a zip a tester
  double-clicks) and tools/export-game-sdk.ps1 (the game author's SDK; docs/game-authoring.md).

.DESCRIPTION
  A scene file (engine.scene.v1) names its content by relative paths: a camera path, a placements
  file, a ruins kit, a mesh. Shipping the scene means shipping every file it names, resolved against
  the file naming it, recursively through the JSON files it names in turn — and refusing anything
  that lives where a package may not reach: the owner's local workspace
  (game_engine_local, beside the primary checkout, holds generated assets and workflow files that are never shipped,
  AGENTS.md) and anything outside the roots the caller allows (the repository's content/, an SDK's
  content/, a game repository's own scene directory).

  Two scripts need exactly that rule, so it lives here once rather than as two copies that would
  drift (the brief of roadmap P42).

    Resolve-SceneContent -Scene <scene.json> -Roots <dir>[,<dir>]
        the scene and every file it names, each with the root it was found under
    Get-SceneTraits -Scene <scene.json>
        whether the scene streams a world (--world) and whether its terrain has dunes (--time-rate)
    Test-UnderLocalWorkspace <path>
        the one refusal that holds everywhere: a path under game_engine_local, whatever the spelling
    Get-PathOverlap -Path <path> -Root <dir>
        whether a path is, holds or is inside a folder it must be apart from: what a tool that
        replaces its output folder asks before it removes one (roadmap T481)
    Get-PlainPath <path>
        a whole path without a \\?\ in front, for what is joined to it and written to
#>

Set-StrictMode -Version Latest

$script:LocalWorkspace = 'game_engine_local'

function Test-UnderLocalWorkspace {
  <#
  .SYNOPSIS
    Whether a path is under the owner's local workspace, by name, whatever the spelling (a relative
    climb, a drive letter's case, a junction's name).
  #>
  param([Parameter(Mandatory = $true)][string]$Path)
  $full = [System.IO.Path]::GetFullPath($Path)
  return $full -match [regex]::Escape($script:LocalWorkspace)
}

function Get-ContentRoot {
  <#
  .SYNOPSIS
    The first of $Roots a full path is under, or $null.
  #>
  param([Parameter(Mandatory = $true)][string]$Path, [Parameter(Mandatory = $true)][string[]]$Roots)
  $full = [System.IO.Path]::GetFullPath($Path)
  foreach ($root in $Roots) {
    $prefix = [System.IO.Path]::GetFullPath($root).TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
    if ($full.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) { return $prefix.TrimEnd('\', '/') }
  }
  return $null
}

function Get-PlainPath {
  <#
  .SYNOPSIS
    A whole path by its drive or its share: \\?\D:\x and \\?\UNC\server\share\x are D:\x and
    \\server\share\x, which GetFullPath leaves alone.
  .DESCRIPTION
    It throws where the plain path would be another one: a device that is no drive or share, and a name
    after \\?\ that ends in a dot or a space (`..` is one), which is taken as written there and read as
    another without it. What writes to a path uses the plain one, so that `..` in what is joined to it
    is a climb for everybody.
  #>
  param([Parameter(Mandatory = $true)][string]$Path)
  $full = [System.IO.Path]::GetFullPath($Path)
  if ($full -notmatch '^\\[\\?][?.]\\') { return $full }
  # The one `.` that is no name is the prefix's own, of \\.\.
  if (@(($full -split '[\\/]') -match '[. ]$' -ne '.').Count -gt 0) { throw "$Path has a name that ends in a dot or a space, which is another one without the prefix" }
  if ($full -match '^\\[\\?][?.]\\UNC\\(.+)$') { $plain = '\\' + $Matches[1] }
  elseif ($full -match '^\\[\\?][?.]\\([A-Za-z]:([\\/].*)?)$') { $plain = $Matches[1] }
  else { throw "$Path names a device, not a folder of a drive or a share" }
  return [System.IO.Path]::TrimEndingDirectorySeparator([System.IO.Path]::GetFullPath($plain + '\'))
}

function Resolve-LinkedPath {
  <#
  .SYNOPSIS
    Where a path leads once every link on it (a symbolic link, a junction) is followed. The path need
    not exist: what is there is followed and the rest is kept as written.
  .DESCRIPTION
    It throws where it cannot tell: a link it may not read, links that lead back to each other, a
    device path that names no drive or share, a name with a stream's colon in it on Windows. A caller
    about to remove something takes that as a no.
    What .NET gives no target for is kept under the name it was given: a drive letter made with
    `subst`, a folder another volume is mounted on, this machine reached through a share of its own.
  #>
  param([Parameter(Mandatory = $true)][string]$Path)
  $full = Get-PlainPath $Path
  $separators = [char[]]@([System.IO.Path]::DirectorySeparatorChar, [System.IO.Path]::AltDirectorySeparatorChar)
  for ($followed = 0; $followed -lt 64; $followed++) {
    $at = [System.IO.Path]::GetPathRoot($full)
    $names = $full.Substring($at.Length).Split($separators, [System.StringSplitOptions]::RemoveEmptyEntries)
    # NTFS takes `repo:$I30:$INDEX_ALLOCATION` for the folder `repo`, and no folder's own name has a colon.
    if ($IsWindows -and @($names -match ':').Count -gt 0) { throw "$Path has a colon in a name, which is a stream of a folder or file and not one of its own" }
    $target = $null
    for ($i = 0; $i -lt $names.Length -and $null -eq $target; $i++) {
      $at = [System.IO.Path]::Combine($at, $names[$i])
      $entry = [System.IO.DirectoryInfo]::new($at)
      if ([int]$entry.Attributes -eq -1) { return $full }  # nothing here, so nothing to follow below it
      if ($entry.Attributes -band [System.IO.FileAttributes]::ReparsePoint) { $target = $entry.ResolveLinkTarget($false) }
    }
    if ($null -eq $target) { return $full }
    $next = $target.FullName
    for (; $i -lt $names.Length; $i++) { $next = [System.IO.Path]::Combine($next, $names[$i]) }
    $full = [System.IO.Path]::GetFullPath($next)
  }
  throw "$Path leads through more than 64 links"
}

function Get-PathOverlap {
  <#
  .SYNOPSIS
    How a path meets a folder it must be apart from: 'is', 'holds' or 'is inside', or $null when the
    two are apart.
  .DESCRIPTION
    Both are compared as written and as Resolve-LinkedPath finds them, so neither a link to the folder
    nor a link in it is taken for somewhere else. They are compared name by name, never as the start
    of a string: `repo2` is not inside `repo`. Case is ignored on Windows and counts elsewhere, as the
    file systems have it. It throws where Resolve-LinkedPath does. It reads and changes nothing.
  .PARAMETER Only
    The answers that matter to the caller. A path has two names, and by one it may hold the folder and
    by the other be inside it (a link in the folder to one above it): the answer not asked for would
    hide the other.
  #>
  param([Parameter(Mandatory = $true)][string]$Path, [Parameter(Mandatory = $true)][string]$Root,
        [ValidateSet('is', 'holds', 'is inside')][string[]]$Only = @('is', 'holds', 'is inside'))
  $names = if ($IsWindows) { [System.StringComparer]::OrdinalIgnoreCase } else { [System.StringComparer]::Ordinal }
  $separators = [char[]]@([System.IO.Path]::DirectorySeparatorChar, [System.IO.Path]::AltDirectorySeparatorChar)
  foreach ($p in @((Resolve-LinkedPath $Path), (Get-PlainPath $Path))) {
    foreach ($r in @((Resolve-LinkedPath $Root), (Get-PlainPath $Root))) {
      $a = $p.Split($separators, [System.StringSplitOptions]::RemoveEmptyEntries)
      $b = $r.Split($separators, [System.StringSplitOptions]::RemoveEmptyEntries)
      $shared = 0
      while ($shared -lt $a.Length -and $shared -lt $b.Length -and $names.Equals($a[$shared], $b[$shared])) { $shared++ }
      $met = if ($shared -eq $a.Length -and $shared -eq $b.Length) { 'is' } elseif ($shared -eq $a.Length) { 'holds' } elseif ($shared -eq $b.Length) { 'is inside' }
      if ($met -and $met -in $Only) { return $met }
    }
  }
  return $null
}

function Get-JsonStrings($value) {
  if ($null -eq $value) { return }
  if ($value -is [string]) { $value; return }
  if ($value -is [System.Collections.IEnumerable]) {
    foreach ($v in $value) { Get-JsonStrings $v }
    return
  }
  if ($value -is [psobject]) {
    foreach ($p in $value.PSObject.Properties) { Get-JsonStrings $p.Value }
  }
}

function Resolve-SceneContent {
  <#
  .SYNOPSIS
    The scene and every file it names, resolved against the file naming it.
  .DESCRIPTION
    Each string value of the scene's JSON that is a relative path to an existing file or directory
    beside it is content; a directory is every file under it; a JSON file it names (a camera path,
    a placements file, a kit's index) is read for its own names in turn. Every file must be under
    one of $Roots and never under the local workspace: the first one that is not stops the walk
    with a terminating error naming it, so a package is whole or nothing.
  .OUTPUTS
    One object per file, in the order found, with `Path` (the full path) and `Root` (the root it
    was found under, for the relative path a package or an SDK keeps it at).
  #>
  param(
    [Parameter(Mandatory = $true)][string]$Scene,
    [Parameter(Mandatory = $true)][string[]]$Roots
  )
  $files = [System.Collections.Generic.List[object]]::new()
  $seen = @{}
  function Add-Named([string]$path) {
    $full = [System.IO.Path]::GetFullPath($path)
    if ($seen.ContainsKey($full)) { return }
    $seen[$full] = $true
    if (Test-UnderLocalWorkspace $full) {
      throw "the scene names $full, which is under $($script:LocalWorkspace): the owner's generated assets and workflow files are never shipped"
    }
    $root = Get-ContentRoot -Path $full -Roots $Roots
    if ($null -eq $root) {
      throw "the scene names $full, which is outside the content a package may carry ($($Roots -join ', '))"
    }
    if (Test-Path -LiteralPath $full -PathType Container) {
      foreach ($f in Get-ChildItem -LiteralPath $full -Recurse -File) { Add-Named $f.FullName }
      return
    }
    $files.Add([pscustomobject]@{ Path = $full; Root = $root })
    if ($full.EndsWith('.json', [System.StringComparison]::OrdinalIgnoreCase)) {
      $dir = Split-Path $full -Parent
      $json = Get-Content -LiteralPath $full -Raw | ConvertFrom-Json -Depth 64
      foreach ($s in (Get-JsonStrings $json)) {
        if ($s.Length -eq 0 -or $s.Length -gt 400 -or $s -match '[\*\?"<>|]' -or $s.Contains("`n")) { continue }
        if ([System.IO.Path]::IsPathRooted($s)) { continue }
        $candidate = Join-Path $dir $s
        # Of a name past Linux's limit Test-Path there does not say no, as on Windows, but fails, and one
        # such string ended the walk (T484). These two only say no; $dir is whole, so the path is.
        if (-not $IsWindows -and -not ([System.IO.File]::Exists($candidate) -or [System.IO.Directory]::Exists($candidate))) { continue }
        if (Test-Path -LiteralPath $candidate) { Add-Named $candidate }
      }
    }
  }
  $scenePath = [System.IO.Path]::GetFullPath($Scene)
  if (-not (Test-Path -LiteralPath $scenePath -PathType Leaf)) { throw "no scene file $Scene" }
  Add-Named $scenePath
  return $files.ToArray()
}

function Get-SceneTraits {
  <#
  .SYNOPSIS
    What the run script has to know about a scene: whether it streams a world (a `world` block or
    `ruins`: `--world` is passed only then, since engine-view refuses it for a scene with nothing to
    stream) and whether its terrain has dunes (a `terrain` block with `bands`: `--time-rate` is
    passed only then, since the dunes' time-lapse needs the dune generator).
  #>
  param([Parameter(Mandatory = $true)][string]$Scene)
  $json = Get-Content -LiteralPath $Scene -Raw | ConvertFrom-Json -Depth 64
  $streams = ($null -ne $json.PSObject.Properties['world']) -or ($null -ne $json.PSObject.Properties['ruins'])
  $dunes = ($null -ne $json.PSObject.Properties['terrain']) -and ($null -ne $json.terrain) -and
           ($null -ne $json.terrain.PSObject.Properties['bands'])
  return [pscustomobject]@{ Streams = [bool]$streams; Dunes = [bool]$dunes; Json = $json }
}

Export-ModuleMember -Function Resolve-SceneContent, Get-SceneTraits, Test-UnderLocalWorkspace, Get-ContentRoot, Get-PathOverlap, Get-PlainPath
