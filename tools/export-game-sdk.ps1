#requires -Version 7
<#
.SYNOPSIS
  Writes the game author's SDK: a self-contained folder a game repository builds, runs and packages
  a game module against, without a checkout of the engine (docs/game-authoring.md; roadmap P42).

.DESCRIPTION
  tools/export-game-sdk.ps1 -Preset msvc-release -Out <dir> [-Zip <file>] [-Scenes <paths...>]
                            [-BuildDir <dir>] [-Force]

  A game the project ships lives in its own repository and pins an engine build (ADR-0047,
  roadmap P18). Until now the engine side of that repository was a checkout, a configured and
  built preset, and an exported build command whose build/<preset>/game_modules/build_config.cmake
  holds absolute paths into that build tree. This script makes it a folder the author copies:

    include/      the public headers a module compiles against: exactly the directories the
                  build's exported command lists (core/*/include and foundation/hotload/include),
                  their contents merged, nothing from any src/
    schemas/      the schema root schemac resolves `.schema` imports against
    bin/          schemac.exe (the host tool), engine-view.exe (the preset's; shaders embedded),
                  engine-content.exe (the content tool: a container built as a step of its own,
                  `matgen`; roadmap T233), engine-host.exe and engine-cli.exe (the protocol host
                  and its client, for a game's own tools: T239) and game/walk_poc.dll, the worked
                  example a new author runs first. Every one is a static executable; outside a
                  checkout none finds a derived-data root or a material pack by itself, so each is
                  named one (`--ddc`, `--materials`, matgen's `--out`, `render.load`'s `ddc`;
                  docs/game-authoring.md)
    shell/        the browser shell engine-host --listen serves (from bin/../shell, as in a build)
    cmake/        EngineGameModuleBuild.cmake and a relocatable build_config.cmake: every path
                  into the tree rewritten relative to the config's own directory, so the folder
                  can be moved or unzipped anywhere; the compiler and MSVC environment are the
                  exporting machine's, and tools/build-module.ps1 re-derives them through vswhere
                  on a machine without them
    content/      the test scenes a game can start from (desert-endless and ruins-walk by default,
                  -Scenes for others) with every file each names, and a ruins kit generated where
                  a scene names one the tree does not commit; content/sessions/walk-synthetic.jsonl,
                  a two-second recorded walk for offscreen runs; content/materials/, the material
                  pack with its LICENSES.md, when this checkout has one fetched
                  (tools/fetch-materials.ps1)
    tools/        build-module.ps1, run-game.ps1, package-game.ps1 (the tree's own script,
                  which runs from this layout) and session-power.ps1 (T373) with tools/lib/
    sdk.json      the engine commit and whether it was dirty, the preset, the CPU baseline, the
                  hotload ABI version, the export date, the scenes carried
    README.md     what the folder is, the three commands, where the contract is documented
    LICENSE       the engine's Apache-2.0, which the headers and binaries here are under, with
                  NOTICE
    third_party/  LICENSES.md, the components the build has, and under licenses/ the licence text of
                  each: what tools/package-game.ps1 puts in a package made from this folder
                  (docs/ci/package-notices.md)
    .engine-sdk-export  the mark of an export: what -Force asks for before it replaces a folder

  **An SDK without its notices is not exported.** They are collected before anything at -Out is
  touched, so a component with no licence text is exit 2 with the component and the folder it was
  looked for in, -Out as it was (an SDK already there is an earlier export, whole, -Force or not) and
  no -Zip written. sdk.json, by which every reader knows an SDK, is written after them.

  An -Out that is not empty is refused, unless -Force is given and the folder carries the mark: all
  that is in it is then removed, sdk.json first and the mark last, and the SDK written anew, the mark
  first. A folder that is not empty and has no mark, or whose mark is a link or a folder, is refused with
  -Force too and nothing in it is touched; so is an SDK exported before there was a mark (2026-12-25),
  which is removed by hand. A finished SDK keeps its mark: without it no -Force could replace one. Run
  from inside the folder it would empty, it is refused before anything goes; an empty one it may be run
  from.

  Before anything else, with -Force or without, mark or none, it refuses an -Out that is this repository, holds it
  or is inside it, by whatever path either is named (a relative path, another case, a link, a drive
  made with New-PSDrive: Get-PathOverlap in lib/GameContent.psm1; roadmap T481), and one it cannot
  follow to where it leads. -Zip is held to the same, there and then, and is refused where it is the output,
  holds it or is inside it. It names a file that ends in .zip, a new one too, and one already there is
  replaced only with -Force; a folder, a link, a read-only file and a file of another name are never
  (roadmap T488).
  A scene whose ruins kit would be written anywhere but inside -Out (it climbs with `..`, is a whole path,
  names a drive, has a name Windows does not take as written) is refused before anything is written, naming
  the scene and the kit (roadmap T484).
  Whatever can be told without starting a program is told before the old export is removed: a scene or a
  file of the tree that is not there, a listed folder of headers, an -Out that holds the build. A program
  of the build that then fails leaves a folder with no sdk.json and the mark.
  It then refuses a build without build/<preset>/game_modules/build_config.cmake (one configured
  without the hotload capability, such as msvc-minimal: it builds no module and exports no command).
  Linux is not covered yet: the suffix and flags are the preset's, and a Linux SDK would be a Linux
  preset's export.

.EXAMPLE
  tools/export-game-sdk.ps1 -Preset msvc-release -Out D:\sdk\engine-sdk -Zip D:\sdk\engine-sdk.zip
#>
[CmdletBinding()]
param(
  [string]$Preset = 'msvc-release',
  [string]$BuildDir,
  [Parameter(Mandatory = $true)][string]$Out,
  [string]$Zip,
  [string[]]$Scenes = @('content/test-scenes/desert-endless/scene.json', 'content/test-scenes/ruins-walk/scene.json'),
  [switch]$Force
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

Import-Module (Join-Path $PSScriptRoot 'lib/GameContent.psm1') -Force

# ProviderPath: on a share .Path begins with the provider's name, which is no path to .NET, so no -Out
# would meet the repository.
$Root = [System.IO.Path]::GetFullPath((Resolve-Path (Join-Path $PSScriptRoot '..')).ProviderPath)
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
$ExeSuffix = if ($IsWin) { '.exe' } else { '' }
if (-not $BuildDir) { $BuildDir = Join-Path $Root "build/$Preset" }
$BuildDir = [System.IO.Path]::GetFullPath($BuildDir)
$Bin = Join-Path $BuildDir 'bin'

function Refuse([string]$why) {
  Write-Error "export-game-sdk: $why" -ErrorAction Continue
  exit 2
}
# From the caller's location, `\sdk` and `D:sdk` too: the process's own directory, which GetFullPath
# alone would take their drive or folder from, is another place once a session has moved.
function Full([string]$p) {
  return [System.IO.Path]::GetFullPath($p, (Get-Location -PSProvider FileSystem).ProviderPath)
}
# A whole path as the file system has it, a PowerShell drive resolved to the folder it stands for.
function Get-OwnPath([string]$full) { return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($full) }
# A path this tool replaces is never the repository, never holds it and is never inside it (T481). It is
# asked of the path as the cmdlets take it, Remove-Item first, and as .NET does: a drive made with
# New-PSDrive stands for any folder to the one and for none to the other.
function Assert-OutsideRepository([string]$what, [string]$given, [string]$full) {
  try {
    $overlap = Get-PathOverlap -Path (Get-OwnPath $full) -Root $Root
    if (-not $overlap) { $overlap = Get-PathOverlap -Path $full -Root $Root }
  }
  catch { Refuse "the $what $given ($full) could not be followed to where it leads, so it may be the repository ${Root}: $($_.Exception.Message)" }
  if ($overlap) {
    Refuse "the $what $given ($full) $overlap the repository $Root; an SDK is a copy the author takes elsewhere, and what stands where it is written is replaced"
  }
}
# The mark of an export (T481): the first thing written into -Out and the last thing removed from it, so
# an export carries it whether it is finished, stopped part way or half removed. Never sdk.json, which is
# written near the end. A plain file: a link would vouch for one folder with another's mark.
$MarkName = '.engine-sdk-export'
$MarkText = @'
This folder is a game SDK written by the engine's tools/export-game-sdk.ps1.
With -Force that script removes everything in this folder and writes it anew, and it does so only
where this file is. Delete this file to keep what is here.
'@
function Test-Marked([string]$folder) {
  $mark = Get-Item -LiteralPath (Join-Path $folder $MarkName) -Force -ErrorAction SilentlyContinue
  return $mark -is [System.IO.FileInfo] -and -not ($mark.Attributes -band [System.IO.FileAttributes]::ReparsePoint)
}
# Whether a path an export goes to has something in it; a file there is refused.
function Test-Holding([string]$folder) {
  if (-not (Test-Path -LiteralPath $folder)) { return $false }
  if (-not (Test-Path -LiteralPath $folder -PathType Container)) { Refuse "$folder is not a folder, and an SDK is one" }
  return @(Get-ChildItem -LiteralPath $folder -Force).Count -gt 0
}
function Assert-Marked([string]$folder) {
  if (Test-Marked $folder) { return }
  Refuse "$folder is not empty and has no mark of an export (a plain file $MarkName), so nothing in it was touched, and -Force does not change that; if it is an SDK from before the mark, remove it by hand, or export to another folder"
}
# Nobody stands in a folder that is emptied: Windows stops at the folder the caller is in, with half of
# the others gone, and elsewhere the caller is left in a folder that is no more. Both of its places are
# asked, since they part once a session has moved.
function Assert-CallerOutside([string]$folder) {
  foreach ($place in (Get-Location -PSProvider FileSystem).ProviderPath, [System.Environment]::CurrentDirectory) {
    try { $overlap = Get-PathOverlap -Path $place -Root $folder -Only 'is', 'is inside' }
    catch { Refuse "the folder this runs from, $place, could not be followed to where it leads, so it may be in the output ${folder}: $($_.Exception.Message)" }
    if ($overlap) { Refuse "the folder this runs from, $place, $overlap the output $folder, which -Force would empty, so nothing in it was touched; run it from a folder outside" }
  }
}
function Assert-Replaceable {
  if (-not (Test-Holding $OutDir)) { return }
  Assert-Marked $OutDir
  if (-not $Force) { Refuse "$OutDir exists and is not empty; -Force replaces it" }
  Assert-CallerOutside $OutDir
}
# The names in a path that Windows does not take as they are written: it drops a dot or a space at a
# path's end, so `.. ` is a name in one and a climb at its end; a device's name is the device in whatever
# folder; and one it cannot write is found too late. `.` and `..` themselves are told by characters: -in
# compares by a language's rules, and to those `..` and a control character are `..`.
function Get-OddNames([string]$path) {
  return $path.Split([char[]]'\/') | Where-Object { $_ -cnotmatch '^\.\.?\z' -and ($_ -match '[. ]$|[\x00-\x1f<>"|?*]|^(con|prn|aux|nul|conin\$|conout\$|(com|lpt)[0-9¹²³]) *(\.|$)' -or $_.Length -gt 255) }
}
# What -Zip may name (T488): a file that ends in .zip and is not there, or with -Force one that is. A file
# carries no mark, so its name is all that says it may be replaced; it is asked of a new one too, which
# could otherwise be written once and never again. Of the path as given and as the file system has it, since
# Windows reads `old.zip.` as `old.zip` and may call thesis.zipped THESIS~1.ZIP. By characters, case aside
# as Windows has it: by a language's rules one that is drawn as nothing is nothing.
function Assert-ZipReplaceable {
  if ($IsWin -and @(Get-OddNames $zipPath.Substring([System.IO.Path]::GetPathRoot($zipPath).Length)).Count -gt 0) { Refuse "the zip $zipPath has a name Windows does not take as it is written; name another file" }
  $there = $null
  try { $there = [System.IO.File]::GetAttributes($zipPath) }
  catch [System.IO.FileNotFoundException], [System.IO.DirectoryNotFoundException] { }
  catch { Refuse "the zip $zipPath could not be looked at, so what is there may be any file: $($_.Exception.Message)" }
  $kept = 'so it was not touched, and -Force does not change that; name another file'
  if ($there -band [System.IO.FileAttributes]::ReparsePoint) { Refuse "the zip $zipPath is a link, $kept" }
  if ($there -band [System.IO.FileAttributes]::Directory) { Refuse "the zip $zipPath is a folder, $kept" }
  foreach ($name in $Zip, $zipPath) {
    if (-not $name.EndsWith('.zip', [System.StringComparison]::OrdinalIgnoreCase)) { Refuse "the zip $Zip ($zipPath) does not end in .zip, and no other file is written or replaced; name one that does" }
  }
  if ($there -band [System.IO.FileAttributes]::ReadOnly) { Refuse "the zip $zipPath is read-only, $kept" }
  if ($null -ne $there -and -not $Force) { Refuse "the zip $zipPath is already there; -Force replaces it" }
  $above = Split-Path $zipPath -Parent
  while ($above -and -not (Test-Path -LiteralPath $above)) { $above = Split-Path $above -Parent }
  if (-not $above -or -not (Test-Path -LiteralPath $above -PathType Container)) { Refuse "the zip $zipPath can have no folder made for it: $(if ($above) { "$above is a file" } else { 'its drive or share is not there' })" }
}
# The one place that removes an export: whole, stopped part way or half removed. It asks every question
# but -Force itself, the repository's first, so no caller can leave one out, and asks them all before
# anything goes. sdk.json goes first, so that a removal stopped part way (a program still running from
# the old SDK) leaves nothing that is taken for an SDK (T458), and the mark last, so that the next one
# may finish it. The folder itself stays.
function Remove-Export([string]$folder) {
  Assert-OutsideRepository 'folder' $folder $folder
  if (-not (Test-Holding $folder)) { return }
  Assert-Marked $folder
  Assert-CallerOutside $folder
  $olds = @(Get-ChildItem -LiteralPath $folder -Force | Where-Object { if ($IsWin) { $_.Name -ne $MarkName } else { $_.Name -cne $MarkName } })
  # Remove-Item takes a path as Windows reads it, without a dot or a space at its end: `bin.` would be
  # `bin`, and `.. ` this folder with its mark.
  foreach ($old in $olds) { if ($IsWin -and $old.Name -match '[. ]$') { Refuse "$folder holds '$($old.Name)', a name Windows takes for another, so nothing in it was touched; remove the folder by hand" } }
  foreach ($old in @($olds | Where-Object { $_.Name -eq 'sdk.json' }) + @($olds | Where-Object { $_.Name -ne 'sdk.json' })) { Remove-Item -LiteralPath $old.FullName -Recurse -Force }
  if (Test-Marked $folder) { Remove-Item -LiteralPath (Join-Path $folder $MarkName) -Force }
}
# What -Force is for: the old export at -Out goes, and without -Force there is none to go.
function Clear-OldExport {
  Assert-OutsideRepository 'output' $Out $OutDir
  Assert-Replaceable
  Remove-Export $OutDir
}
function Write-Utf8([string]$path, [string]$text) {
  [System.IO.File]::WriteAllText($path, $text.Replace("`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))
}

# ---- refusals ----------------------------------------------------------------------------------

# First of all, before the build is looked for and anything is made: -Force removes all that is in this
# folder, and until T481 a folder that holds the repository was not refused, nor any other.
$OutDir = Full $Out
Assert-OutsideRepository 'output' $Out $OutDir
# From here by the folder's own path: through a drive of New-PSDrive's the cmdlets would empty an old
# export and .NET, which knows no such drive, could not write the new one. And without a \\?\ in front,
# after which `..` in what is joined to it would be no climb to whoever compares it.
$OutDir = Get-PlainPath (Get-OwnPath $OutDir)
if ($Zip) {
  $zipPath = Full $Zip
  Assert-OutsideRepository 'zip' $Zip $zipPath
  # In full once more: a short name after a \\?\ is the file's own only without it.
  $zipPath = Full (Get-PlainPath (Get-OwnPath $zipPath))
  $overlap = Get-PathOverlap -Path $zipPath -Root $OutDir
  if ($overlap) { Refuse "the zip $zipPath $overlap the output $OutDir; name a file beside it" }
  Assert-ZipReplaceable
}
Assert-Replaceable
# The owner's local folder (game_engine_local, beside the primary checkout) is where generated outputs live, so an SDK
# may be exported there; what is refused is content *from* it inside a package or an SDK, which the
# scene resolver and package-game.ps1 enforce on their inputs.
$config = Join-Path $BuildDir 'game_modules/build_config.cmake'
if (-not (Test-Path -LiteralPath $config -PathType Leaf)) {
  Refuse "no ${config}: the build at $BuildDir was configured without the hotload capability (ENGINE_WITH_HOTLOAD=OFF, or a minimal preset), so it builds no game module and exports no build command; export from a preset that has it, such as msvc-release"
}
$engineView = Join-Path $Bin "engine-view$ExeSuffix"
if (-not (Test-Path -LiteralPath $engineView)) { Refuse "no $engineView; build the preset first (tools/dev.ps1 build -Preset $Preset)" }
# The content tool goes into the SDK (T233), so a game builds a container or runs matgen as a step
# of its own; it is linked statically, like engine-view, and carries no library the viewer does not.
$engineContent = Join-Path $Bin "engine-content$ExeSuffix"
if (-not (Test-Path -LiteralPath $engineContent)) { Refuse "no $engineContent; build the preset first (tools/dev.ps1 build -Preset $Preset)" }
# The protocol host and its client (T239, the Toronto proof of concept's G-T63): a game's own tool
# runs the host of the SDK it is pinned to, never a copy taken from another build.
$engineHost = Join-Path $Bin "engine-host$ExeSuffix"
$engineCli = Join-Path $Bin "engine-cli$ExeSuffix"
foreach ($exe in @($engineHost, $engineCli)) {
  if (-not (Test-Path -LiteralPath $exe)) { Refuse "no $exe; build the preset first (tools/dev.ps1 build -Preset $Preset)" }
}
$shellDir = Join-Path $BuildDir 'shell'
# The listener's page beside them: a host --listen whose shell is missing serves nothing a browser
# can open, so an export without it is refused rather than shipped half (T239).
if (-not (Test-Path -LiteralPath (Join-Path $shellDir 'index.html') -PathType Leaf)) { Refuse "no $shellDir/index.html; build the preset first (tools/dev.ps1 build -Preset $Preset)" }
$walkPoc = Join-Path $Bin "game/walk_poc.dll"
if (-not $IsWin) { $walkPoc = Join-Path $Bin 'game/walk_poc.so' }
if (-not (Test-Path -LiteralPath $walkPoc)) { Refuse "no $walkPoc; it is built with engine-view when the hotload capability is on" }

# ---- the exported command's configuration -------------------------------------------------------

$configText = Get-Content -LiteralPath $config -Raw
$gm = @{}
foreach ($m in [regex]::Matches($configText, '(?m)^set\((GM_\w+) \[==\[(.*?)\]==\]\)\s*$')) {
  $gm[$m.Groups[1].Value] = $m.Groups[2].Value
}
$gmMsvc = $configText -match '(?m)^set\(GM_MSVC TRUE\)'
foreach ($k in @('GM_CXX', 'GM_FLAGS', 'GM_DEFINES', 'GM_INCLUDES', 'GM_SCHEMAC', 'GM_SCHEMA_ROOT', 'GM_SUFFIX')) {
  if (-not $gm.ContainsKey($k)) { Refuse "$config has no $k; it was written by another cmake/EngineGameModule.cmake than this tree's" }
}
$includeDirs = @($gm['GM_INCLUDES'] -split ';' | Where-Object { $_ })
$schemac = $gm['GM_SCHEMAC']
if (-not (Test-Path -LiteralPath $schemac -PathType Leaf)) { Refuse "no $schemac (the build's schemac); build the preset first" }
$schemaRoot = $gm['GM_SCHEMA_ROOT']
foreach ($dir in $includeDirs) { if (-not (Test-Path -LiteralPath $dir -PathType Container)) { Refuse "the exported command lists $dir, which does not exist" } }
if (-not (Test-Path -LiteralPath $schemaRoot -PathType Container)) { Refuse "the exported command names the schemas at $schemaRoot, which do not exist" }

# ---- what else an export needs, told before the old one goes (T481) ------------------------------

# An old export is lost only where the new one can follow, so whatever can be told without starting a
# program is told before Clear-OldExport: here, the scenes and the licences below. A program of the build
# that fails, or a full disk, is found only after it.
foreach ($source in @($BuildDir) + $includeDirs + @($schemac, $schemaRoot)) {
  try { $overlap = Get-PathOverlap -Path $OutDir -Root $source -Only 'is', 'holds' }
  catch { Refuse "$source, which the export is made from, could not be followed to where it leads: $($_.Exception.Message)" }
  if ($overlap) { Refuse "the output $OutDir $overlap $source, which the export is made from" }
}
$treeFiles = @('cmake/EngineGameModuleBuild.cmake', 'tools/sdk/build-module.ps1', 'tools/sdk/run-game.ps1', 'tools/package-game.ps1', 'tools/session-power.ps1', 'tools/lib/BoardPower.psm1',
               'content/input-logs/sessions/fly-synthetic.jsonl', 'apps/engine_view/walk.h', 'foundation/hotload/include/foundation/hotload/module_abi.h')
foreach ($rel in $treeFiles) {
  $file = [System.IO.Path]::GetFullPath((Join-Path $Root $rel))
  if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { Refuse "no $file, which an export carries or reads" }
}
# The header the synthetic walk takes its camera and columns from.
$flySession = Join-Path $Root 'content/input-logs/sessions/fly-synthetic.jsonl'
$flyHeader = (Get-Content -LiteralPath $flySession -TotalCount 1) | ConvertFrom-Json -Depth 16 -AsHashtable
# The walk block's version is the walker's own, read from its header: a recording at any other is
# refused whole, and a number kept here went stale the first time the version moved without it
# (W307, 2026-12-13: version 4, and this file still wrote 3).
$walkHeaderFile = Join-Path $Root 'apps/engine_view/walk.h'
if ((Get-Content -LiteralPath $walkHeaderFile -Raw) -notmatch 'k_walk_version\s*=\s*(\d+)\s*;') { Refuse "$walkHeaderFile names no k_walk_version" }
$walkVersion = [int]$Matches[1]
$abi = 0
$abiHeader = Join-Path $Root 'foundation/hotload/include/foundation/hotload/module_abi.h'
if ((Get-Content -LiteralPath $abiHeader -Raw) -match 'k_abi_version\s*=\s*(\d+)') { $abi = [int]$Matches[1] }
if ($abi -eq 0) { Refuse "no k_abi_version in $abiHeader" }

# ---- where the scenes would have it write --------------------------------------------------------

# Every path a scene names becomes one under -Out, and its ruins kit does by the scene's word alone: the
# kit is generated where the copied scene looks for it, and a kit of `../../../../x` was written beside
# the output (T484). So the places are judged here, while nothing is written, and one that is not inside
# the output is refused, never moved in: the scene would not find it there. By its name alone: a link
# outside that leads in is no place inside, and one in the old export is gone when the place is made.
# Character by character: by a language's rules `..\` does not begin a path whose next name begins with an
# accent that joins the `\`, and a kit that climbed to such a folder was taken for one inside.
$ContentRoot = Join-Path $Root 'content'
function Assert-InOutput([string]$target, [string]$named) {
  $rel = [System.IO.Path]::GetRelativePath($OutDir, $target)
  if ($rel -in '.', '..' -or $rel.StartsWith("..$([System.IO.Path]::DirectorySeparatorChar)", [System.StringComparison]::Ordinal) -or [System.IO.Path]::IsPathRooted($rel)) {
    Refuse "$named, which would be written to $target, not inside the output $OutDir; nothing was exported"
  }
}
# Linux's limits on one file name and on a whole path, in bytes, which a name in UTF-8 is counted by.
$MaxNameBytes = 255
$MaxPathBytes = 4095
function Test-PastLinuxLimits([string]$full) {
  $utf8 = [System.Text.Encoding]::UTF8
  return $utf8.GetByteCount($full) -gt $MaxPathBytes -or @($full.Split('/') | Where-Object { $utf8.GetByteCount($_) -gt $MaxNameBytes }).Count -gt 0
}
function Get-KitTarget([string]$scene, [string]$copied, [string]$kit) {
  $named = "the scene $scene names the kit $kit"
  $path = $kit.Replace('\', '/')
  # No path from the scene's folder: one from a root, or of a drive, a provider or a stream, by its colon.
  if ($path.StartsWith('/') -or $path.Contains(':')) { Refuse "$named, which is no path from the scene's folder; nothing was exported" }
  if (@(Get-OddNames $path).Count -gt 0) { Refuse "$named, a path with a name Windows does not take as it is written; nothing was exported" }
  try {
    $target = [System.IO.Path]::GetFullPath((Join-Path (Split-Path $copied -Parent) $path))
    # Windows' GetFullPath throws this itself; elsewhere it takes any length, and the kit's folder failed
    # to be made once the old export was gone.
    if (-not $IsWindows -and (Test-PastLinuxLimits $target)) { throw [System.IO.PathTooLongException]::new() }
  }
  catch { Refuse "$named, which is no path: $($_.Exception.Message); nothing was exported" }
  Assert-InOutput $target $named
  return $target
}
$plans = [ordered]@{}
foreach ($scene in $Scenes) {
  $scenePath = if ([System.IO.Path]::IsPathRooted($scene)) { Full $scene } else { Full (Join-Path $Root $scene) }
  if (-not (Test-Path -LiteralPath $scenePath -PathType Leaf)) { Refuse "no scene $scene" }
  try { $files = @(Resolve-SceneContent -Scene $scenePath -Roots @($ContentRoot)) }
  catch { Refuse $_.Exception.Message }
  $copies = @(foreach ($f in $files) {
    $target = [System.IO.Path]::GetFullPath((Join-Path $OutDir "content/$([System.IO.Path]::GetRelativePath($ContentRoot, $f.Path))"))
    Assert-InOutput $target "the scene $scene names $($f.Path)"
    [pscustomobject]@{ From = $f.Path; To = $target }
  })
  $sceneRel = [System.IO.Path]::GetRelativePath($ContentRoot, $scenePath).Replace('\', '/')
  $traits = Get-SceneTraits -Scene $scenePath
  $kits = @()
  if ($null -ne $traits.Json.PSObject.Properties['ruins'] -and $null -ne $traits.Json.ruins) {
    $kits = @(foreach ($entry in @($traits.Json.ruins)) {
      if ($null -eq $entry.PSObject.Properties['kit'] -or -not $entry.kit) { continue }
      [pscustomobject]@{ Named = [string]$entry.kit; To = (Get-KitTarget $scene (Join-Path $OutDir "content/$sceneRel") ([string]$entry.kit)) }
    })
  }
  # A kit the tree has is copied with the scene; one it has not is generated, under the one name
  # `engine-content ruins-kit` writes.
  foreach ($kit in $kits) {
    if ($kit.To -notin $copies.To -and (Split-Path $kit.To -Leaf) -ne 'kit.json') { Refuse "the scene $scene names the kit $($kit.Named), which the tree does not have, and one is generated as kit.json and nothing else; nothing was exported" }
  }
  $plans[$scene] = [pscustomobject]@{ Rel = $sceneRel; Traits = $traits; Copies = $copies; Kits = $kits }
}

# The licences (roadmap T458, docs/ci/package-notices.md): every component's text is found here, while
# -Out is still as it was, and written first below.
$noticeModules = @('tools/lib/ThirdPartyNotices.psm1', 'tools/lib/LicenseCheck.psm1')
try {
  Import-Module (Join-Path $Root $noticeModules[0]) -Force
  $collected = Get-ThirdPartyNotices -Root $Root -BuildDir $BuildDir
}
catch { Refuse "nothing was exported: $($_.Exception.Message)" }

Write-Host "export-game-sdk: $Preset from $BuildDir -> $OutDir"
# Only now, with the build, its command, the tree's files, the scenes and every licence text found whole,
# is the old export removed. Every question is asked once more there; what another program changes in the
# folder after that is not seen.
Clear-OldExport
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Write-Utf8 (Join-Path $OutDir $MarkName) "$MarkText`n"
foreach ($d in @('include', 'schemas', 'bin/game', 'cmake', 'content/sessions', 'tools/lib')) {
  New-Item -ItemType Directory -Force -Path (Join-Path $OutDir $d) | Out-Null
}

# LICENSE, NOTICE and third_party/: the engine's own licence and the notices of what the binaries
# hold, at the paths NOTICE names. The module that writes them here goes along, because it is what
# the SDK's package-game.ps1 reads them back with: neither script spells the place.
try { $notices = Write-ThirdPartyNotices -Root $Root -Collected $collected -Destination $OutDir }
catch { Refuse "$OutDir is not an SDK, it has no sdk.json: $($_.Exception.Message)" }
foreach ($rel in $noticeModules) { Copy-Item -LiteralPath (Join-Path $Root $rel) -Destination (Join-Path $OutDir 'tools/lib') -Force }
Write-Host ("notices:  {0} works, {1} files ({2:N1} MB); not in this build: {3}" -f $notices.Carried, $notices.Files.Count, ($notices.Bytes / 1MB), $(if ($notices.NotInBuild) { $notices.NotInBuild -join ', ' } else { 'none' }))

# include/: the contents of each listed directory, merged. Every one of them is a module's public
# include/ (core/<module>/include holds core/<module>/..., foundation/hotload/include holds
# foundation/hotload/...), so the merge is a union with nothing colliding; a module compiles
# against the same headers the tree's own modules do, and nothing from any src/ is here. A
# directory under the build tree would be generated code (schema headers); none is listed today,
# and one that appears is copied the same way and named in sdk.json's `includes` as generated.
$includes = @()
$buildPrefix = $BuildDir.TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
foreach ($dir in $includeDirs) {
  $full = [System.IO.Path]::GetFullPath($dir)
  $generated = $full.StartsWith($buildPrefix, [System.StringComparison]::OrdinalIgnoreCase)
  $rel = if ($generated) { 'build/' + [System.IO.Path]::GetRelativePath($BuildDir, $full).Replace('\', '/') }
         else { [System.IO.Path]::GetRelativePath($Root, $full).Replace('\', '/') }
  Copy-Item -Path (Join-Path $full '*') -Destination (Join-Path $OutDir 'include') -Recurse -Force
  $includes += [ordered]@{ source = $rel; generated = [bool]$generated }
}

# schemas/: the root schemac resolves imports against; the build file stays out.
Get-ChildItem -LiteralPath $schemaRoot -Recurse -File | Where-Object { $_.Name -ne 'CMakeLists.txt' } | ForEach-Object {
  $rel = [System.IO.Path]::GetRelativePath($schemaRoot, $_.FullName)
  $target = Join-Path $OutDir "schemas/$rel"
  New-Item -ItemType Directory -Force -Path (Split-Path $target -Parent) | Out-Null
  Copy-Item -LiteralPath $_.FullName -Destination $target -Force
}

# bin/
Copy-Item -LiteralPath $schemac -Destination (Join-Path $OutDir "bin/schemac$ExeSuffix") -Force
Copy-Item -LiteralPath $engineView -Destination (Join-Path $OutDir "bin/engine-view$ExeSuffix") -Force
Copy-Item -LiteralPath $engineContent -Destination (Join-Path $OutDir "bin/engine-content$ExeSuffix") -Force
Copy-Item -LiteralPath $engineHost -Destination (Join-Path $OutDir "bin/engine-host$ExeSuffix") -Force
Copy-Item -LiteralPath $engineCli -Destination (Join-Path $OutDir "bin/engine-cli$ExeSuffix") -Force
# The listener's page: engine-host --listen serves <exe>/../shell, so the SDK keeps the build's layout.
Copy-Item -LiteralPath $shellDir -Destination (Join-Path $OutDir 'shell') -Recurse -Force
Copy-Item -LiteralPath $walkPoc -Destination (Join-Path $OutDir 'bin/game') -Force

# cmake/: the command, and its configuration made relocatable. GM_INCLUDES becomes the one merged
# include/, schemac and the schema root are named from the config's own directory, and the
# compiler, flags, definitions and the MSVC environment are kept as recorded: they are what the
# engine was built with, and a module has to be compiled with the same ones (the CPU baseline,
# floating-point contraction off, the runtime library). On a machine without the recorded
# compiler, tools/build-module.ps1 derives one through vswhere (cmake/EngineGameModuleBuild.cmake).
Copy-Item -LiteralPath (Join-Path $Root 'cmake/EngineGameModuleBuild.cmake') -Destination (Join-Path $OutDir 'cmake') -Force
$relocatable = @"
# Generated by tools/export-game-sdk.ps1 from $Preset's build_config.cmake (cmake/EngineGameModule.cmake).
# Read by EngineGameModuleBuild.cmake beside it. Every path into the SDK is relative to this file,
# so the folder can be moved; the compiler and the MSVC environment are the exporting machine's,
# and tools/build-module.ps1 substitutes this machine's when they are not here.
get_filename_component(GM_SDK_ROOT "`${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(GM_CXX [==[$($gm['GM_CXX'])]==])
set(GM_MSVC $(if ($gmMsvc) { 'TRUE' } else { 'FALSE' }))
set(GM_FLAGS [==[$($gm['GM_FLAGS'])]==])
set(GM_DEFINES [==[$($gm['GM_DEFINES'])]==])
set(GM_INCLUDES "`${GM_SDK_ROOT}/include")
set(GM_LINK_FLAGS [==[$($gm['GM_LINK_FLAGS'])]==])
set(GM_SCHEMAC "`${GM_SDK_ROOT}/bin/schemac$ExeSuffix")
set(GM_SCHEMA_ROOT "`${GM_SDK_ROOT}/schemas")
set(GM_SUFFIX [==[$($gm['GM_SUFFIX'])]==])
set(GM_ENV_INCLUDE [==[$($gm['GM_ENV_INCLUDE'])]==])
set(GM_ENV_LIB [==[$($gm['GM_ENV_LIB'])]==])
set(GM_ENV_PATH [==[$($gm['GM_ENV_PATH'])]==])
"@
Write-Utf8 (Join-Path $OutDir 'cmake/build_config.cmake') $relocatable

# content/: each scene and every file it names, at its path under content/, so the scene's own
# relative paths resolve. A ruins kit the tree does not commit (content/test-scenes/ruins-walk's
# kit/ is generated, never committed) is generated into the SDK's copy by the build's own
# engine-content, so the scene runs from the SDK as it does from a checkout.
$carried = @()
foreach ($scene in $Scenes) {
  $plan = $plans[$scene]
  foreach ($copy in $plan.Copies) {
    New-Item -ItemType Directory -Force -Path (Split-Path $copy.To -Parent) | Out-Null
    Copy-Item -LiteralPath $copy.From -Destination $copy.To -Force
  }
  $kits = @()
  foreach ($kit in $plan.Kits) {
    $kits += $kit.Named
    if (Test-Path -LiteralPath $kit.To -PathType Leaf) { continue }
    $kitDir = Split-Path $kit.To -Parent
    New-Item -ItemType Directory -Force -Path $kitDir | Out-Null
    try { & $engineContent ruins-kit $kitDir | Out-Null } catch { Refuse "$engineContent could not be started: $($_.Exception.Message)" }
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $kit.To -PathType Leaf)) { Refuse "engine-content ruins-kit $kitDir failed ($LASTEXITCODE)" }
  }
  $carried += [ordered]@{ scene = "content/$($plan.Rel)"; world = $plan.Traits.Streams; dunes = $plan.Traits.Dunes; kits_generated = $kits }
  Write-Host ("scene:    content/{0} ({1} files{2})" -f $plan.Rel, $plan.Copies.Count, $(if ($kits.Count) { ", kit generated" } else { '' }))
}

# content/materials/: the material pack, when this checkout has one fetched (tools/fetch-materials.ps1;
# docs/subsystems/materials.md) — the default sets a generated mesh's parts fall back to, with its
# LICENSES.md beside them — so a game made from the SDK draws its palms and rocks as the tree does.
# Nothing else under content/materials is the repository's but its README.md, which goes too.
$packDir = Join-Path $ContentRoot 'materials'
$withPack = Test-Path -LiteralPath (Join-Path $packDir 'pack.json')
if ($withPack) {
  New-Item -ItemType Directory -Force -Path (Join-Path $OutDir 'content') | Out-Null
  Copy-Item -LiteralPath $packDir -Destination (Join-Path $OutDir 'content') -Recurse -Force
  Write-Host ("materials: content/materials ({0} files)" -f @(Get-ChildItem -LiteralPath $packDir -Recurse -File).Count)
}

# content/input-map.json: the action map this build's sessions fly with, written by the build's own
# engine-view (`--dump-action-map`, roadmap P47) with its hash. A game pins the map it ships with by
# this file, not by a number in a test (docs/game-authoring.md, "The action map"): a game's
# recordings name this hash, and tools/run-game.ps1 passes the file as `--input-map`.
$mapFile = Join-Path $OutDir 'content/input-map.json'
New-Item -ItemType Directory -Force -Path (Split-Path $mapFile -Parent) | Out-Null
& $engineView --dump-action-map $mapFile | Out-Null
if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $mapFile)) { Refuse "engine-view --dump-action-map failed ($LASTEXITCODE)" }
# The hash as the text engine-view wrote: a u64 past 2^63 does not survive PowerShell's JSON
# numbers, so it is carried as digits from here on.
$mapText = Get-Content -LiteralPath $mapFile -Raw
if ($mapText -notmatch '"hash":\s*(\d+)') { Refuse "$mapFile carries no hash" }
$mapHash = $Matches[1]

# content/sessions/walk-synthetic.jsonl: a recorded walk for offscreen runs. engine-view's --game
# runs offscreen only as a replay, and a recording's header has to carry the action map's hash and
# the walker's numbers as this build has them. The camera and the columns come from the committed
# synthetic fly session (content/input-logs/sessions/fly-synthetic.jsonl, regenerated from code and
# held byte for byte by apps/engine_view/tests/fly_tests.cpp), the **map is the exported one above**
# — the fly session's is the first revision, which has no `interact`, so a replay of it never
# pressed E for a game (before 2026-10-18 it did not) — and the walk block is the walker's
# defaults (apps/engine_view/walk.h, WalkParams). Two seconds at 240 Hz: W held from tick 10, E
# (interact) pressed at tick 40, inside the twenty frames (80 ticks) the SDK's test runs. The start
# is high over the ground so it is above any scene's terrain; the walker drops.
$session = [ordered]@{}
foreach ($k in $flyHeader['session'].Keys) { $session[$k] = $flyHeader['session'][$k] }
$session['recorded_by'] = 'synthetic: tools/export-game-sdk.ps1 (a walk for offscreen runs of a game module)'
$session['scene'] = [ordered]@{ scene = ''; mesh = ''; procedural = ''; grid = 0; grid_instances = 0 }
$session['start'] = [ordered]@{ position = @(0.0, 300.0, 0.0); yaw = 0.0; pitch = -0.2 }
$session['ticks'] = 480
$session['walk'] = [ordered]@{
  version = $walkVersion; height = 1.8; radius = 0.3; eye_height = 1.65; speed = 1.5; sprint = 5.0
  max_slope_deg = 40.0; step_height = 0.35; gravity = 9.81; jump_speed = 4.0
  collision = [ordered]@{ spacing_m = 1.0; radius_tiles = 1.5; max_tiles = 2; mesh_error_m = 0.05; ground_error_m = 0.05; max_refreshes = 2 }
  start_walking = $true
}
$header = [ordered]@{ columns = $flyHeader['columns']; map = 0; session = $session; type = $flyHeader['type']; version = $flyHeader['version'] }
$headerLine = ($header | ConvertTo-Json -Depth 16 -Compress)
if ($headerLine -notmatch '"map":0,') { Refuse 'the synthetic session header has no map field to fill' }
$headerLine = $headerLine.Replace('"map":0,', "`"map`":$mapHash,")
$events = @('[10,"key",26,1.0,0]', '[40,"key",8,1.0,0]', '[41,"key",8,0.0,0]')
Write-Utf8 (Join-Path $OutDir 'content/sessions/walk-synthetic.jsonl') ((@($headerLine) + $events) -join "`n")

# tools/
Copy-Item -LiteralPath (Join-Path $Root 'tools/sdk/build-module.ps1') -Destination (Join-Path $OutDir 'tools') -Force
Copy-Item -LiteralPath (Join-Path $Root 'tools/sdk/run-game.ps1') -Destination (Join-Path $OutDir 'tools') -Force
Copy-Item -LiteralPath (Join-Path $Root 'tools/package-game.ps1') -Destination (Join-Path $OutDir 'tools') -Force
Copy-Item -LiteralPath (Join-Path $Root 'tools/lib/GameContent.psm1') -Destination (Join-Path $OutDir 'tools/lib') -Force
# T373: the card's watts beside a session, for a game's launcher (bench.md, "The card's watts beside a
# window session").
Copy-Item -LiteralPath (Join-Path $Root 'tools/session-power.ps1') -Destination (Join-Path $OutDir 'tools') -Force
Copy-Item -LiteralPath (Join-Path $Root 'tools/lib/BoardPower.psm1') -Destination (Join-Path $OutDir 'tools/lib') -Force

# ---- sdk.json: what this SDK is --------------------------------------------------------------

$versionLine = (& $engineView --version 2>$null | Out-String).Trim()
$stamp = $null
try { $stamp = $versionLine | ConvertFrom-Json } catch { }
if ($null -eq $stamp -or -not $stamp.commit) { Refuse "engine-view --version printed no build stamp: $versionLine" }
$cpuBaseline = 'unknown'
foreach ($line in (Get-Content -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt'))) {
  if ($line -match '^ENGINE_CPU_BASELINE(?::[A-Z]+)?=(.*)$') { $cpuBaseline = $Matches[1].Trim(); break }
}

$sdkJson = [ordered]@{
  format = 'engine.game.sdk'
  version = 1
  commit = [string]$stamp.commit
  dirty = [bool]$stamp.dirty
  preset = $Preset
  cpu_baseline = $cpuBaseline
  abi_version = $abi
  exported_utc = (Get-Date).ToUniversalTime().ToString('o')
  exported_on = [ordered]@{ machine = [Environment]::MachineName; os = [Environment]::OSVersion.VersionString }
  compiler = $gm['GM_CXX']
  module_suffix = $gm['GM_SUFFIX']
  includes = $includes
  scenes = $carried
  materials = $(if ($withPack) { 'content/materials' } else { $null })
  session = 'content/sessions/walk-synthetic.jsonl'
  action_map = 'content/input-map.json'
  example_module = "bin/game/walk_poc$($gm['GM_SUFFIX'])"
  content_tool = "bin/engine-content$ExeSuffix"
  contract = 'docs/subsystems/apps.md#the-game-contract'
  authoring_guide = 'docs/game-authoring.md'
}
Write-Utf8 (Join-Path $OutDir 'sdk.json') ($sdkJson | ConvertTo-Json -Depth 8)

# ---- README.md --------------------------------------------------------------------------------

$commitShort = ([string]$stamp.commit).Substring(0, [Math]::Min(12, ([string]$stamp.commit).Length))
$sceneList = ($carried | ForEach-Object { "- ``$($_.scene)``$(if ($_.world) { ' (streams a world)' })$(if ($_.kits_generated.Count) { ' - its ruins kit generated at export' })" }) -join "`n"
$readme = @"
# The engine's game SDK

Everything a game module needs from the engine, in one folder: the headers a module compiles
against, the schema compiler, the build command, engine-view to run it in, engine-content to
build its content with, two scenes to start from, and the tool that packs a build for a tester. It was exported from engine commit
``$commitShort``$(if ($stamp.dirty) { ' (with local changes)' }), preset ``$Preset``, CPU baseline ``$cpuBaseline``,
hotload ABI $abi (``sdk.json`` has every field). A game repository pins this folder and that commit;
``tools/new-game-repo.ps1`` in the engine's tree makes one from it.

**What a game module is**, and the contract it is written against — one struct of state, ``on_load``,
``game_tick``, the ``GameTick`` view, the services — is documented in the engine's tree, not here,
because the services change with the engine and a copy would go stale:
``docs/game-authoring.md`` (the author's guide) and ``docs/subsystems/apps.md``, "The game contract",
at the commit above. The headers in ``include/foundation/hotload/`` are the contract's source.

## The three commands

`````powershell
tools/build-module.ps1 -Source <dir of .cpp and .schema> -Out <file.dll>
tools/run-game.ps1     -Module <file.dll> -Scene content/test-scenes/desert-endless/scene.json [-Report report.json] [-Offscreen [-Frames n]]
tools/package-game.ps1 -ModuleDll <file.dll> -Scene <scene.json> [-Out <zip>]
& tools/session-power.ps1 -Report <report.json> -Command <engine-view> -ArgumentList @(...)   # the card's watts over a session's frames
`````

Run the worked example first: ``tools/run-game.ps1 -Module bin/game/walk_poc.dll -Scene content/test-scenes/desert-endless/scene.json``
(W A S D walks, the mouse looks, E interacts, Escape twice ends). Build a module while
``run-game.ps1`` has it open and the session swaps the new build in with its state carried.
``-Offscreen`` replays ``content/sessions/walk-synthetic.jsonl`` with no window — the same ticks
every time, so a module's state after it is a function of the module alone. ``package-game.ps1``
makes the zip a tester double-clicks and sends ``report.json`` back from; a scene of the game's own
is packaged with its directory's content, a scene from ``content/`` with the SDK's.

## Building content

``bin/engine-content`` is the engine's content tool, the build's own. Outside an engine checkout it
finds no derived-data root and no material pack by itself, as ``engine-view`` does not, so every
command names them inside the game's repository:

`````powershell
bin/engine-content build <mesh.gltf> --cache --ddc <repo>/ddc        # the container engine-view --ddc <repo>/ddc loads from then on
bin/engine-content build <mesh.gltf> <out.clusters>                   # or a container at a path of the game's
bin/engine-content matgen --out <repo>/content/materials/generated    # the engine's generated material sets, once
bin/engine-content info <file.clusters>                               # what a container holds, as one JSON line
`````

A host reads the generated sets with ``--materials <repo>/content/materials``.

## A game's own tools: the protocol host

``bin/engine-host`` is the engine as a server (JSON-RPC 2.0, ``--stdio`` or a loopback
``--listen``) and ``bin/engine-cli`` its one-call client, which starts the host beside itself. A
tool runs these, the SDK's own, so it draws with the engine its game is pinned to. Outside a
checkout the host finds no derived-data root by itself: give it a root it may write
(``--root work=<repo>/work:rw``) and name a ``ddc`` under it in every ``render.load``, which is
where the loaded meshes' cache and the device's pipeline cache go (``<ddc>/pipeline-cache``): the
first picture of a scene compiles the renderer's pipelines once, and every later process on the
same ``ddc`` reads them back.

`````powershell
bin/engine-host --listen 127.0.0.1:0 --root work=<repo>/work:rw    # prints its port and token
bin/engine-cli --root work=<repo>/work:rw render.load '{"scene":"<repo>/work/scene.json","ddc":"<repo>/work/ddc"}'
`````

## What is here

| Path | What |
|---|---|
| ``include/`` | the public headers of the engine's core modules and ``foundation/hotload`` (``module_abi.h``, ``module_state.h``): what a module may include; nothing from any ``src/`` |
| ``schemas/`` | the schema root; a module's ``.schema`` may import from it |
| ``bin/`` | ``schemac`` (the schema compiler), ``engine-view`` (the preset's build, shaders embedded), ``engine-content`` (the content tool, above), ``engine-host`` and ``engine-cli`` (the protocol host and its client, above), ``game/walk_poc.dll`` (the example) |
| ``shell/`` | the browser page ``engine-host --listen`` serves |
| ``cmake/`` | ``EngineGameModuleBuild.cmake`` and ``build_config.cmake``: the engine's exact compiler flags, with every path into this folder relative to the config, so the folder can be moved |
| ``content/`` | the scenes:
$sceneList
| | ``sessions/walk-synthetic.jsonl``: two seconds of walking with E pressed once, for ``-Offscreen``, recorded against ``input-map.json`` |
| | ``input-map.json``: the action map the SDK's engine-view flies with and its ``hash``; pin it by this file (``tools/run-game.ps1`` passes it as ``--input-map``) |
| ``tools/`` | the three commands and ``lib/GameContent.psm1`` |
| ``sdk.json`` | the commit, preset, baseline, ABI, date and scenes |
| ``$MarkName`` | says this folder is an export, which a later export with ``-Force`` may empty and write anew; delete it to keep what is here |
| ``LICENSE``, ``NOTICE`` | the engine's licence |
| ``third_party/`` | ``LICENSES.md``, the components the engine's build has, and the licence text of each under ``licenses/`` |

## Requirements

Windows x64 with PowerShell 7 (``winget install Microsoft.PowerShell``), CMake 3.28 or later (on
PATH, or Visual Studio's), and Visual Studio 2022 or later with "Desktop development with C++".
``build_config.cmake`` records the compiler and environment of the machine that exported this SDK;
on another machine ``build-module.ps1`` finds Visual Studio through ``vswhere`` and uses its
compiler with the same flags. The GPU needs a Vulkan driver. **Linux is not covered by this
export**: the module suffix and the flags are ``$Preset``'s; a Linux SDK is a Linux preset's export,
which nothing writes yet.

## Licence

The headers, binaries and content in this folder are the engine's, under the Apache License 2.0
(``LICENSE``, ``NOTICE``): a game built against them owes attribution and nothing else. The
third-party components the binaries link are listed with their licences in
``third_party/LICENSES.md``, every one permissive, and each one's licence text is under
``third_party/licenses/``. Those licences ask for the texts wherever the binaries go:
``tools/package-game.ps1`` puts them in every zip it makes, and makes none without them. The game's
own code, assets and licence are the author's — the engine's own reference game chose GPL-3.0 code
with non-commercial assets (its ADR-0047), and nothing here chooses for anyone else.
"@
Write-Utf8 (Join-Path $OutDir 'README.md') $readme

# ---- the result ---------------------------------------------------------------------------------

$bytes = (Get-ChildItem -LiteralPath $OutDir -Recurse -File | Measure-Object Length -Sum).Sum
Write-Host ("sdk:      {0} ({1:N1} MB, {2} files)" -f $OutDir, ($bytes / 1MB), (Get-ChildItem -LiteralPath $OutDir -Recurse -File).Count)
if ($Zip) {
  # Asked again, since an export takes a while: a file that came here meanwhile is nobody's old zip.
  Assert-ZipReplaceable
  New-Item -ItemType Directory -Force -Path (Split-Path $zipPath -Parent) | Out-Null
  if (Test-Path -LiteralPath $zipPath -PathType Leaf) { Remove-Item -LiteralPath $zipPath -Force }
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  [System.IO.Compression.ZipFile]::CreateFromDirectory($OutDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $true)
  Write-Host ("zip:      {0} ({1:N1} MB)" -f $zipPath, ((Get-Item -LiteralPath $zipPath).Length / 1MB))
}
exit 0
