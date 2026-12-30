#requires -Version 7
<#
.SYNOPSIS
  The game author's kit, end to end (roadmap P42; docs/game-authoring.md). Runs under CTest as two
  tests (T489): `tools.game_sdk_refusals` (-Part refusals: what needs no build and no device, so no
  lock) and `tools.game_sdk` (-Part build: what needs the build it is given, and starts engine-view).

.DESCRIPTION
  -Part build. From the build it runs in: export an SDK into the test's own scratch directory
  (tools/export-game-sdk.ps1), instantiate the repository template from it
  (tools/new-game-repo.ps1), build the template's module through the repository's build.ps1 (the
  SDK's build-module.ps1 over the relocatable config), run it offscreen for 20 frames through
  run.ps1 (the SDK's run-game.ps1 replaying the synthetic walk, with --report), check the report
  has `exit`, `machine`, `frames` and a `game` block whose `ticks` is positive, then pack it with
  the SDK's package-game.ps1 (-ModuleDll on that module, the SDK's desert scene) and check the zip
  holds package.json, run.cmd and the module. Before the module is built, the SDK's own
  engine-content (T233), from the repository with every root named there: a mesh built into its ddc/ and read back with `info`,
  the SDK's engine-cli and engine-host (T239) answering engine.methods,
  one generated material set into its content/materials/generated, and matgen's refusal when no
  --out is named outside a checkout. The refusals are checked too: an export from a build with a
  component's licence text missing (T458), a template name that is not an identifier. The licences are
  followed the whole way: in the SDK, and in the zips packed from it.

  -Part refusals, before all of that when both run, and with no build: an export never writes over the repository (roadmap T481).
  The exporter runs from a stand-in repository in a scratch directory of its own, onto that
  repository, the folders that hold it and folders inside it, by every kind of name a path has, with
  -Force and without. Then what -Force may replace: a folder that is empty or carries an export's mark,
  and no other, and at -Zip an old zip and no other file (T488). **No -Out in this script is, holds or is inside a real checkout**, and none may be: the
  exporter empties its -Out, and a case is there for the day the refusal is broken.

  It owns nothing outside its scratch directories — a fresh GUID each under the system temp
  directory, so two copies (another worktree, CI beside a developer) never share one — and removes
  them, a few tens of megabytes, unless it fails or -KeepTemp says to keep them. It skips the build's
  part, with a sentence and exit 0, when the build has no
  game_modules/build_config.cmake (no hotload capability: the minimal preset builds no module and
  exports no command) and off Windows (an exported SDK does not cover Linux yet). engine-view takes the machine-wide GPU lock itself (the switch is set
  below); when it gave up
  waiting (exit 75) this script exits 75 too, which CTest reads as skipped, unless a check had
  failed before it, and when the machine
  has no usable device (exit 3) it says so and passes, as the C++ end-to-end cases do.

      pwsh tools/export-game-sdk.Tests.ps1 -BuildDir build/msvc-debug [-Part all|refusals|build] [-KeepTemp]
      pwsh tools/export-game-sdk.Tests.ps1 -Part refusals [-KeepTemp]     # reads no build, so names none
#>
[CmdletBinding()]
param(
  [string]$BuildDir = '',
  [ValidateSet('all', 'refusals', 'build')][string]$Part = 'all',
  [switch]$KeepTemp
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$PSNativeCommandUseErrorActionPreference = $false
# The engine-view this starts reads no machine's material pack, as no test does (the test main's
# switch, which a script is not run under; docs/subsystems/materials.md, "Where the hosts find it").
$env:ENGINE_DEFAULT_MATERIALS = '0'
# **Its engine-view takes the machine-wide GPU lock for as long as it has a device open** (ADR-0049),
# as a process a test main starts does; this script is not a test main, so it sets the switch that
# main would have, unless the caller set it (`0` turns it off). Until 2026-11-17 nothing set it here,
# and since T89 put two GPU tests of one CTest run side by side, this one's device went beside the
# other chain's (review B3 of batch 67).
if (-not $env:ENGINE_GPU_LOCK_ON_DEVICE) { $env:ENGINE_GPU_LOCK_ON_DEVICE = '1' }

$Root =(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ($Part -ne 'refusals') {
  # Said and not skipped: a run that was meant to have a build and names none would else read green.
  if (-not $BuildDir) { Write-Host "export-game-sdk.Tests: -Part $Part needs -BuildDir <build directory>; -Part refusals needs none" -ForegroundColor Red; exit 2 }
  $BuildDir = [System.IO.Path]::GetFullPath($BuildDir)
}
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$differed = New-Object System.Collections.Generic.List[string]   # what Test-Same found since the last check
function Check([bool]$ok, [string]$what) {
  $script:checks++
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok    $what" } else {
    $failures.Add($what); Write-Host "  FAIL  $what" -ForegroundColor Red
    Format-Differences $differed | ForEach-Object { Write-Host "        $_" }
    Get-TestChildReport | ForEach-Object { Write-Host "        $_" }
  }
  $differed.Clear()
}
function Run([string]$script, [string[]]$arguments) {
  # Past the 1800 s its engine-view may wait for the GPU lock, and under this test's 2400 s.
  $r = Invoke-TestChild -Script $script -Arguments $arguments -HostArguments '-NonInteractive', '-ExecutionPolicy', 'Bypass' -TimeoutSeconds 2100
  return [pscustomobject]@{ Code = $r.Code; Output = $r.Out }
}

# ---- an export never writes over the repository (T481) ------------------------------------------
# The exporter takes the folder above its own tools/ for the repository, so a copy of it in $pen has a
# stand-in there. What keeps every run inside $pen, with the refusal broken as with it whole: each
# -Out and -Zip is a path under $pen, or a relative one that climbs no higher than $pen from the
# caller's folder, the script's or the stand-in's root; one through a drive or a share of the test's
# own has $pen's name in it, which no other folder has; every link leads to a folder of $pen; and the
# stand-in has no build, so the exporter stops at the refusal for that before it empties its -Out.
# Never give that stand-in a build. The second one, $works/repo, has a build of empty files, so that the
# exporter does empty its -Out; each it is given is a folder of $pen by the same three rules, and no
# relative climb, two folders at the most, leaves $pen from the caller's folder, the script's or the root.
$pen = [System.IO.Path]::GetFullPath((Join-Path ([System.IO.Path]::GetTempPath()) ("engine-sdk-out-test-" + [System.Guid]::NewGuid().ToString('N'))))
$ring = Join-Path $pen 'outer/ring'
$standIn = [System.IO.Path]::GetFullPath((Join-Path $ring 'repo'))
$caller = Join-Path $pen 'outer/desk/caller'
$linkDir = Join-Path $pen 'outer/links'
$works = [System.IO.Path]::GetFullPath((Join-Path $pen 'outer/works'))
$markName = '.engine-sdk-export'
$links = New-Object System.Collections.Generic.List[string]

function Add-Link([string]$at, [string]$target) {
  New-Item -ItemType $(if ($IsWin) { 'Junction' } else { 'SymbolicLink' }) -Path $at -Target $target | Out-Null
  $links.Add($at)
  return $at
}
# A whole path that Windows takes as written, a dot or a space at its end kept.
function Get-Raw([string]$path) { return $(if ($IsWin) { "\\?\$path" } else { $path }) }
# Every folder, file and link under $pen, a file with its bytes' hash and a link with what it leads to;
# no link is followed.
function Get-PenState {
  [string[]]$state = foreach ($e in Get-ChildItem -LiteralPath $pen -Recurse -Force) {
    if ($e.Attributes -band [System.IO.FileAttributes]::ReparsePoint) { "$($e.FullName) -> $($e.LinkTarget)" }
    # By its raw name on Windows, or `mark.` would be read as `mark`.
    elseif ($e -is [System.IO.FileInfo]) { "$($e.FullName) $([System.Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData([System.IO.File]::ReadAllBytes((Get-Raw $e.FullName)))))" }
    else { $e.FullName }
  }
  # By characters: to a language's order two names a joiner apart are one, and which comes first is chance.
  [System.Array]::Sort($state, [System.StringComparer]::Ordinal)
  return $state -join "`n"
}
# When each file, folder and link in $folders was written and what is set on it.
function Get-Times([string[]]$folders) {
  return @(Get-ChildItem -LiteralPath $folders -Recurse -Force | ForEach-Object { "$($_.FullName) $($_.LastWriteTimeUtc.Ticks) $($_.Attributes)" }) -join "`n"
}
# A line of either picture as the name it is of and its fields, each with its value.
function Read-Entry([string]$line) {
  if ($line -cmatch '^(.+) ([0-9A-F]{64})\z') { return @{ Name = $Matches[1]; Fields = [ordered]@{ 'is' = 'a file'; 'bytes' = $Matches[2] } } }
  if ($line -cmatch '^(.+) (\d{15,}) (-?\w+(?:, \w+)*)\z') { return @{ Name = $Matches[1]; Fields = [ordered]@{ 'written' = [datetime]::new([long]$Matches[2], [System.DateTimeKind]::Utc).ToString('o'); 'attributes' = $Matches[3] } } }
  if ($line -cmatch '^(.+?) -> (.*)\z') { return @{ Name = $Matches[1]; Fields = [ordered]@{ 'is' = 'a link'; 'leads to' = $Matches[2] } } }
  return @{ Name = $line; Fields = [ordered]@{ 'is' = 'a folder' } }
}
# What differs between two pictures of one kind, a line for each entry made, removed or changed. It
# decides nothing: whether two are the same is the comparison of their text, in Test-Same.
function Get-Differences([string]$was, [string]$now) {
  $old = [System.Collections.Generic.SortedDictionary[string, object]]::new([System.StringComparer]::Ordinal)
  $new = [System.Collections.Generic.SortedDictionary[string, object]]::new([System.StringComparer]::Ordinal)
  foreach ($line in $was -split "`n") { if ($line) { $e = Read-Entry $line; $old[$e.Name] = $e.Fields } }
  foreach ($line in $now -split "`n") { if ($line) { $e = Read-Entry $line; $new[$e.Name] = $e.Fields } }
  $said = @(
    foreach ($name in $old.Keys) {
      if (-not $new.ContainsKey($name)) { "removed: $name"; continue }
      $a = $old[$name]; $b = $new[$name]
      $fields = foreach ($f in @($a.Keys) + @($b.Keys | Where-Object { $_ -notin $a.Keys })) { if ("$($a[$f])" -cne "$($b[$f])") { "$f '$($a[$f])', now '$($b[$f])'" } }
      if ($fields) { "changed: ${name}: $($fields -join '; ')" }
    }
    foreach ($name in $new.Keys) { if (-not $old.ContainsKey($name)) { "made: $name" } }
  )
  return $(if ($said) { $said } else { 'the same entries, told in another order' })
}
# Those lines as a failed check prints them: the first twenty, and how many more there are.
function Format-Differences([string[]]$lines) {
  $lines | Select-Object -First 20 | ForEach-Object { $_ -replace '[\x00-\x1f\x7f]', '?' }
  if ($lines.Count -gt 20) { "and $($lines.Count - 20) more" }
}
# Whether a picture is the one taken before. Where it is not, the check it is asked for says what differs:
# without that a red here named no file (T536).
function Test-Same([string]$was, [string]$now) {
  if ($now -ceq $was) { return $true }
  foreach ($line in Get-Differences $was $now) { $differed.Add($line) }
  return $false
}
# That state without $folder and what is in it.
function Get-Outside([string]$state, [string]$folder) {
  return @($state -split "`n" | Where-Object { $_ -cne $folder -and -not $_.StartsWith("$folder ") -and -not $_.StartsWith($folder + [System.IO.Path]::DirectorySeparatorChar) }) -join "`n"
}
function Add-File([string]$path, [string]$text) {
  New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent) | Out-Null
  [System.IO.File]::WriteAllText($path, "$text`n")
}
# The exporter into $repo, with every module beside it and not the one it imports today: an exporter
# that dies at an import refuses nothing.
function Copy-Exporter([string]$repo) {
  New-Item -ItemType Directory -Force -Path (Join-Path $repo 'tools/lib') | Out-Null
  Copy-Item -LiteralPath (Join-Path $Root 'tools/export-game-sdk.ps1') -Destination (Join-Path $repo 'tools')
  foreach ($module in Get-ChildItem -LiteralPath (Join-Path $Root 'tools/lib') -File -Filter '*.psm1') { Copy-Item -LiteralPath $module.FullName -Destination (Join-Path $repo 'tools/lib') }
}
# An error record is wrapped at the console's width behind a gutter, inside a path as between words,
# so what a run said is compared with the colours, the gutters and the spaces out of it.
function Get-Bare([string]$text) {
  return ($text -replace '\x1b\[[0-9;]*m', '' -replace '\r?\n\s*\|', '') -replace '\s', ''
}
# The exporter in a process of its own, started from $from: the folder is the process's directory and
# the session's location both. It has nobody to answer a question, so it is told to ask none, and one
# that never ran or is not done in two minutes fails the check after it (tools/lib/TestChild.psm1).
function Invoke-Exporter([string]$script, [string]$from, [string[]]$arguments) {
  Push-Location -LiteralPath $from
  try { $r = Invoke-TestChild -Script $script -Arguments $arguments -HostArguments '-NonInteractive', '-ExecutionPolicy', 'Bypass' -TimeoutSeconds 120 } finally { Pop-Location }
  return [pscustomobject]@{ Code = $r.Code; Output = $r.Out }
}

$penStarted = Get-Date
if ($Part -ne 'build') {   # as far as "the refusals end here"; what is between is not indented for it
try {
  foreach ($d in @((Join-Path $standIn 'kept'), $caller, $linkDir,
                   (Join-Path $ring 'repo2'), (Join-Path $pen 'outer/rin'))) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
  Copy-Exporter $standIn
  foreach ($d in @($standIn, (Join-Path $standIn 'kept'), $ring, (Join-Path $pen 'outer'), (Join-Path $ring 'repo2'), (Join-Path $pen 'outer/rin'), $caller)) {
    [System.IO.File]::WriteAllText((Join-Path $d 'sentinel.txt'), "kept: $d`n")
  }
  $exporter = Join-Path $standIn 'tools/export-game-sdk.ps1'
  $toStandIn = Add-Link (Join-Path $linkDir 'to-repo') $standIn
  $toRing = Add-Link (Join-Path $linkDir 'to-ring') $ring
  $wayOut = Add-Link (Join-Path $standIn 'way-out') $caller
  # Two links that lead to each other, and so nowhere: the second stands where the first one's target was.
  $loop = Join-Path $linkDir 'loop'
  New-Item -ItemType Directory -Force -Path $loop | Out-Null
  $toLoop = Add-Link (Join-Path $linkDir 'to-loop') $loop
  [System.IO.Directory]::Delete($loop)
  $null = Add-Link $loop $toLoop

  $slash = [System.IO.Path]::DirectorySeparatorChar
  $cases = @(
    @{ What = 'the repository'; Out = $standIn; Says = 'is' }
    @{ What = 'the repository with a separator after it'; Out = "$standIn$slash"; Says = 'is' }
    @{ What = 'the repository as `.`, from inside it'; Out = '.'; From = $standIn; Says = 'is' }
    @{ What = 'a link to the repository'; Out = $toStandIn; Says = 'is' }
    @{ What = 'the folder that holds the repository'; Out = $ring; Says = 'holds' }
    @{ What = 'a folder further above it'; Out = (Join-Path $pen 'outer'); Says = 'holds' }
    @{ What = 'the folder that holds it as `..`, from inside it'; Out = '..'; From = $standIn; Says = 'holds' }
    @{ What = 'a link to the folder that holds it'; Out = $toRing; Says = 'holds' }
    @{ What = 'a folder of the repository'; Out = (Join-Path $standIn 'kept'); Says = 'is inside' }
    @{ What = 'a folder of the repository not there yet'; Out = (Join-Path $standIn 'build/new/sdk'); Says = 'is inside' }
    @{ What = 'a folder of it by a relative path, from elsewhere'; Out = '../../ring/repo/kept'; From = $caller; Says = 'is inside' }
    @{ What = 'a folder of it through `..`'; Out = (Join-Path $caller '../../ring/repo2/../repo/./kept'); Says = 'is inside' }
    @{ What = 'a folder of it through a link above it'; Out = (Join-Path $toRing 'repo/kept'); Says = 'is inside' }
    @{ What = 'a link in the repository that leads out of it'; Out = $wayOut; Says = 'is inside' }
    @{ What = 'the repository, the exporter started through a link to it'; Out = $standIn; Script = (Join-Path $toStandIn 'tools/export-game-sdk.ps1'); Repo = $toStandIn; Says = 'is' }
    @{ What = 'a link that leads nowhere'; Out = (Join-Path $toLoop 'sdk'); Says = '' }
    @{ What = 'a zip over a file of the repository, the output elsewhere'; Out = (Join-Path $ring 'repo2'); Zip = (Join-Path $standIn 'sentinel.txt'); Says = 'is inside' }
    @{ What = 'a neighbour whose name begins with the repository''s'; Out = (Join-Path $ring 'repo2'); Apart = $true }
    @{ What = 'a neighbour whose name begins the name of the folder that holds it'; Out = (Join-Path $pen 'outer/rin'); Apart = $true }
  )
  if ($IsWin) {
    $cases += @{ What = 'the repository in another case, with a separator'; Out = "$($standIn.ToUpperInvariant())$slash"; Says = 'is' }
    $cases += @{ What = 'the folder that holds it as a \\?\ path'; Out = "\\?\$([System.IO.Path]::GetFullPath($ring))"; Says = 'holds' }
    # NTFS calls a folder's own index by this name, so it is the repository, which no name in it says.
    $cases += @{ What = 'the repository by the name of its index stream'; Out = "${standIn}:`$I30:`$INDEX_ALLOCATION"; Says = '' }
    # A drive of the caller's session, not of the machine: the cmdlets go by it and .NET knows none, so a
    # comparison of the text alone would be of another folder than the one removed. Gone with its process.
    $letter = [char[]]'XYWVUTSRQ' | Where-Object { -not (Get-PSDrive -Name $_ -ErrorAction SilentlyContinue) } | Select-Object -First 1
    if ($letter) {
      $byDrive = Join-Path $caller 'by-drive.ps1'
      [System.IO.File]::WriteAllText($byDrive, @'
param([string]$Exporter, [string]$Letter, [string]$Folder, [string]$Out, [switch]$Force)
$null = New-PSDrive -Name $Letter -PSProvider FileSystem -Root $Folder -ErrorAction Stop
& $Exporter -Out $Out -Force:$Force
exit $LASTEXITCODE
'@)
      $cases += @{ What = 'the repository through a PowerShell drive'; Out = "${letter}:\$(Split-Path $pen -Leaf)\outer\ring\repo"; Script = $byDrive
                   More = @('-Exporter', $exporter, '-Letter', "$letter", '-Folder', (Split-Path $pen -Parent)); Says = 'is' }
    }
    else { Write-Host '  note  no drive letter is free: the case of a PowerShell drive is not run' }
    # A checkout on a share, which this machine's own share of the scratch directory's drive stands for.
    $shared = '\\localhost\' + $standIn.Substring(0, 1) + '$' + $standIn.Substring(2)
    if (Test-Path -LiteralPath (Join-Path $shared 'tools/export-game-sdk.ps1') -PathType Leaf) {
      $cases += @{ What = 'the repository, both named through a share'; Out = $shared; Script = (Join-Path $shared 'tools/export-game-sdk.ps1'); Repo = $shared; Says = 'is' }
    }
    else { Write-Host '  note  this account cannot open the drive''s own share: the case of a repository on a share is not run' }
  }
  $before = Get-PenState
  foreach ($case in $cases) {
    $from = if ($case.From) { $case.From } else { $caller }
    $script = if ($case.Script) { $case.Script } else { $exporter }
    $repoSeen = if ($case.Repo) { $case.Repo } else { $standIn }
    foreach ($force in $false, $true) {
      $label = "$($case.What)$(if ($force) { ', -Force' })"
      $run = Invoke-Exporter $script $from (@('-Out', $case.Out) + @(if ($case.Zip) { '-Zip', $case.Zip }) + @(if ($case.More) { $case.More }) + @(if ($force) { '-Force' }))
      $bare = Get-Bare $run.Output
      if ($case.Apart) {
        # Not refused by this rule but by the next: it is not empty and no export of ours.
        Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare 'has no mark of an export')) -and -not $bare.Contains('therepository')) "not taken for the repository: $label"
      }
      else {
        $expected = if ($case.Says) { Get-Bare "$($case.Says) the repository $repoSeen;" } else { Get-Bare "could not be followed to where it leads, so it may be the repository ${repoSeen}:" }
        $named = $bare.Contains((Get-Bare $(if ($case.Zip) { "the zip $($case.Zip) (" } else { "the output $($case.Out) (" })))
        Check ($run.Code -eq 2 -and $named -and $bare.Contains($expected) -and -not $bare.Contains('build_config.cmake')) "refused before the build is looked for, naming it and the repository: $label"
      }
      Check (Test-Same $before (Get-PenState)) "and nothing was made, changed or removed: $label"
    }
  }

  # What those checks rest on: a removal is seen. And what the exporter rests on when an old export holds
  # a link: the cmdlet it removes with, called as it calls it, removes the link and not what it leads to.
  $gone = Join-Path $pen 'outer/gone'
  New-Item -ItemType Directory -Force -Path $gone | Out-Null
  [System.IO.File]::WriteAllText((Join-Path $gone 'sentinel.txt'), "gone`n")
  $inGone = Add-Link (Join-Path $gone 'to-repo') $standIn
  $withGone = Get-PenState
  Remove-Item -LiteralPath $gone -Recurse -Force
  $null = $links.Remove($inGone)
  $left = Get-PenState
  Check ($left -cne $withGone) 'a folder that is removed is seen by the comparison'
  Check (Test-Same $before $left) 'and a link to the repository in it goes as a link: the repository is whole'

  # And that a failure of one says what differs (T536): each entry made, removed or changed is named,
  # with the field and both values, in the picture of names and bytes and in that of times and attributes.
  $told = Join-Path $pen 'outer/told'
  $toldAt = [System.IO.Path]::GetFullPath($told) + $slash
  foreach ($name in 'bytes.txt', 'gone.txt', 'set.txt', 'when.txt') { Add-File (Join-Path $told $name) $name }
  $set = Get-Item -LiteralPath (Join-Path $told 'set.txt')
  $when = Get-Item -LiteralPath (Join-Path $told 'when.txt')
  $when.LastWriteTimeUtc = [datetime]::new(2020, 1, 2, 3, 4, 5, [System.DateTimeKind]::Utc)
  $setWas = "$($set.Attributes)"
  $was = Get-PenState
  $times = Get-Times $told
  [System.IO.File]::Delete((Join-Path $told 'gone.txt'))
  $null = [System.IO.Directory]::CreateDirectory((Join-Path $told 'made'))
  [System.IO.File]::WriteAllText((Join-Path $told 'bytes.txt'), 'others')
  $set.Attributes = $set.Attributes -bor [System.IO.FileAttributes]::ReadOnly
  $set.Refresh()
  $when.LastWriteTimeUtc = [datetime]::new(2021, 1, 2, 3, 4, 5, [System.DateTimeKind]::Utc)
  $hashes = foreach ($text in "bytes.txt`n", 'others') { [System.Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData([System.Text.Encoding]::UTF8.GetBytes($text))) }
  $said = @(Get-Differences $was (Get-PenState)) -join '|'
  Check ($said -ceq "changed: ${toldAt}bytes.txt: bytes '$($hashes[0])', now '$($hashes[1])'|removed: ${toldAt}gone.txt|made: ${toldAt}made") "a difference of names and bytes is told by its entries: $said"
  $said = @(Get-Differences $times (Get-Times $told) | Where-Object { $_ -notmatch 'bytes\.txt' }) -join '|'
  Check ($said -ceq "removed: ${toldAt}gone.txt|changed: ${toldAt}set.txt: attributes '$setWas', now '$($set.Attributes)'|changed: ${toldAt}when.txt: written '2020-01-02T03:04:05.0000000Z', now '2021-01-02T03:04:05.0000000Z'|made: ${toldAt}made") "and one of times and attributes: $said"
  $said = @(Format-Differences (Get-Differences '' ((1..25 | ForEach-Object { "entry $_" }) -join "`n")))
  Check ($said.Count -eq 21 -and $said[0] -ceq 'made: entry 1' -and $said[20] -ceq 'and 5 more') 'the first twenty of them, and how many more there are'
  $same = Test-Same $was (Get-PenState)
  Check (-not $same -and $differed.Count -eq 3) 'and the comparison itself keeps them for the check that asked it'
  $set.Attributes = [System.IO.FileAttributes]::Normal
  Remove-Item -LiteralPath $told -Recurse -Force

  # ---- -Force replaces an empty folder or an export, and nothing else ------------------------------
  # The build of this stand-in is files with nothing in them, and its engine-content is a folder, so that
  # it cannot be started: the exporter empties its -Out, marks it, writes the notices (T458) of the one
  # component this build has, the headers, the binaries and the scenes, and is refused once it has made
  # the folder for a scene's kit, which is an export stopped part way. No program of it is ever started.
  $workRepo = Join-Path $works 'repo'
  $worksExporter = Join-Path $workRepo 'tools/export-game-sdk.ps1'
  Copy-Exporter $workRepo
  $stub = Join-Path $workRepo 'build/msvc-release'
  $suffix = if ($IsWin) { '.exe' } else { '' }
  $walkPoc = "bin/game/walk_poc$(if ($IsWin) { '.dll' } else { '.so' })"
  foreach ($rel in @("bin/engine-view$suffix", "bin/engine-host$suffix", "bin/engine-cli$suffix", "bin/schemac$suffix", $walkPoc, 'shell/index.html')) { Add-File (Join-Path $stub $rel) 'no program' }
  $maker = [System.IO.Path]::GetFullPath((Join-Path $stub "bin/engine-content$suffix"))
  Add-File (Join-Path $maker 'words.txt') 'no program'
  $gm = [ordered]@{ GM_CXX = 'none'; GM_FLAGS = ''; GM_DEFINES = ''; GM_INCLUDES = (Join-Path $workRepo 'core/x/include'); GM_SCHEMAC = (Join-Path $stub "bin/schemac$suffix"); GM_SCHEMA_ROOT = (Join-Path $workRepo 'schemas'); GM_SUFFIX = '.none' }
  Add-File (Join-Path $stub 'game_modules/build_config.cmake') (@($gm.Keys | ForEach-Object { "set($_ [==[$($gm[$_])]==])" }) -join "`n")
  # What an export reads of the tree itself, a few words each.
  $treeFiles = [ordered]@{ 'cmake/EngineGameModuleBuild.cmake' = '# words'; 'tools/sdk/build-module.ps1' = '# words'; 'tools/sdk/run-game.ps1' = '# words'; 'tools/package-game.ps1' = '# words'; 'tools/session-power.ps1' = '# words'
    'content/input-logs/sessions/fly-synthetic.jsonl' = '{"columns":[],"map":0,"session":{},"type":"words","version":1}'; 'apps/engine_view/walk.h' = 'k_walk_version = 1;'
    'foundation/hotload/include/foundation/hotload/module_abi.h' = 'k_abi_version = 1;' }
  foreach ($rel in $treeFiles.Keys) { Add-File (Join-Path $workRepo $rel) $treeFiles[$rel] }
  Add-File (Join-Path $gm.GM_INCLUDES 'core/x/a.h') '#pragma once'
  Add-File (Join-Path $gm.GM_SCHEMA_ROOT 'a.schema') 'words'
  # The two scenes an export takes when none is named.
  Add-File (Join-Path $workRepo 'content/test-scenes/desert-endless/scene.json') '{}'
  Add-File (Join-Path $workRepo 'content/test-scenes/ruins-walk/scene.json') '{"ruins":[{"kit":"kit/kit.json"}]}'
  Add-File (Join-Path $stub 'CMakeCache.txt') 'FETCHCONTENT_SOURCE_DIR_ALPHA:PATH='
  Add-File (Join-Path $stub '_deps/alpha-src/LICENSE') "MIT License`n`nCopyright (c) 2020 Alpha`n`nPermission is hereby granted, free of charge, to any person obtaining a copy"
  Add-File (Join-Path $workRepo 'LICENSE') 'the engine''s licence'
  Add-File (Join-Path $workRepo 'NOTICE') 'the engine''s notice'
  Add-File (Join-Path $workRepo 'third_party/LICENSES.md') (@('# Third-party components', '', '| Component | Version | License | Used by | How obtained | Declared as |', '|---|---|---|---|---|---|',
    '| alpha | 1.0 | MIT | domain/x | FetchContent | `alpha` |') -join "`n")
  $stoppedAt = @($markName, 'LICENSE', 'NOTICE', 'third_party/LICENSES.md', 'third_party/licenses/alpha/LICENSE', 'third_party/licenses/index.json',
                 'tools/lib/LicenseCheck.psm1', 'tools/lib/ThirdPartyNotices.psm1', 'include/core/x/a.h', 'schemas/a.schema',
                 "bin/engine-view$suffix", "bin/engine-host$suffix", "bin/engine-cli$suffix", "bin/schemac$suffix", $walkPoc, 'shell/index.html',
                 'cmake/EngineGameModuleBuild.cmake', 'cmake/build_config.cmake', 'content/test-scenes/desert-endless/scene.json', 'content/test-scenes/ruins-walk/scene.json')
  $wentOn = Get-Bare "$maker could not be started"
  $noMark = 'is not empty and has no mark of an export'
  $sdks = [System.IO.Path]::GetFullPath((Join-Path $pen 'outer/sdks'))

  # Read-only with the Archive bit a new file has on Windows. Set to ReadOnly alone a file loses that bit,
  # and gets it back when anything next writes to it. Half a second after the read-only zip below was made
  # an extended attribute was written to it, a hash by its name and the virus scanner's by all signs, so
  # the bit came back between two pictures of the attributes, and no exporter had touched the file (T536).
  $readOnly = [System.IO.FileAttributes]'ReadOnly, Archive'
  # An export as one stands, finished: files, folders, one that is read only, and a link to the repository.
  function Add-OldExport([string]$folder) {
    foreach ($rel in @('sdk.json', 'README.md', 'bin/engine-view.exe', 'include/core/base/types.h')) { Add-File (Join-Path $folder $rel) "old: $rel" }
    [System.IO.File]::SetAttributes((Join-Path $folder 'README.md'), $readOnly)
    $null = Add-Link (Join-Path $folder 'to-repo') $workRepo
  }
  # What a run that replaced $folder leaves: the files it wrote before it was stopped and no other, no
  # link, the mark a plain file with words in it and none written before it, and everything outside the
  # folder as it was.
  function Test-Replaced($run, [string]$folder, [string]$was) {
    $files = @(Get-ChildItem -LiteralPath $folder -Recurse -Force | Where-Object { $_ -is [System.IO.FileInfo] -or $_.LinkType })
    $names = @($files | ForEach-Object { [System.IO.Path]::GetRelativePath($folder, $_.FullName).Replace('\', '/') } | Sort-Object -CaseSensitive) -join '|'
    $mark = Get-Item -LiteralPath (Join-Path $folder $markName) -Force -ErrorAction SilentlyContinue
    return $run.Code -eq 2 -and (Get-Bare $run.Output).Contains($wentOn) -and $names -ceq (@($stoppedAt | Sort-Object -CaseSensitive) -join '|') -and
      $mark -and $mark.Length -gt 0 -and @($files | Where-Object { $_.LinkType }).Count -eq 0 -and
      $mark.LastWriteTimeUtc -le (Get-Item -LiteralPath (Join-Path $folder 'third_party/licenses/index.json')).LastWriteTimeUtc -and
      (Test-Same (Get-Outside $was $folder) (Get-Outside (Get-PenState) $folder))
  }
  $elsewhereMark = Join-Path $pen 'outer/marks'
  Add-File (Join-Path $elsewhereMark $markName) 'a mark of another folder'
  $folders = @(
    @{ What = 'an empty folder'; Plain = ''; Forced = ''; Make = { param($f) } }
    @{ What = 'a finished export, marked'; Plain = 'exists and is not empty; -Force replaces it'; Forced = ''; Make = { param($f) Add-OldExport $f; Add-File (Join-Path $f $markName) 'a mark' } }
    @{ What = 'an export from before the mark, with its sdk.json'; Plain = $noMark; Forced = $noMark; Make = { param($f) Add-OldExport $f } }
    @{ What = 'another checkout'; Plain = $noMark; Forced = $noMark; Make = { param($f) Add-File (Join-Path $f '.git/HEAD') 'ref'; Add-File (Join-Path $f 'AGENTS.md') 'words' } }
    @{ What = 'a folder whose mark is a folder'; Plain = $noMark; Forced = $noMark; Make = { param($f) Add-OldExport $f; Add-File (Join-Path $f "$markName/$markName") 'inside it' } }
    @{ What = 'a folder whose mark is a link to a folder'; Plain = $noMark; Forced = $noMark; Make = { param($f) Add-OldExport $f; $null = Add-Link (Join-Path $f $markName) $elsewhereMark } }
    @{ What = 'a file'; Plain = 'is not a folder'; Forced = 'is not a folder'; Make = { param($f) [System.IO.Directory]::Delete($f); Add-File $f 'a file' } }
    # With -Force alone from here: what counts as a mark, and what a marked folder may hold.
    @{ What = 'an export whose mark is an empty file'; Only = $true; Forced = ''; Make = { param($f) Add-OldExport $f; [System.IO.File]::WriteAllText((Join-Path $f $markName), '') } }
    @{ What = 'an export whose mark is a hard link to another mark'; Only = $true; Forced = ''
       Make = { param($f) Add-OldExport $f; New-Item -ItemType HardLink -Path (Join-Path $f $markName) -Target (Join-Path $elsewhereMark $markName) | Out-Null } }
    @{ What = 'an export whose mark is in capitals'; Only = $true; Forced = $(if ($IsWin) { '' } else { $noMark }); Make = { param($f) Add-OldExport $f; Add-File (Join-Path $f $markName.ToUpperInvariant()) 'a mark' } }
    @{ What = 'an export with hidden, system and read-only files in it, its mark one'; Only = $true; Forced = ''
       Make = { param($f)
         Add-OldExport $f
         foreach ($rel in @('hidden/deep.txt', 'system.txt', $markName)) { Add-File (Join-Path $f $rel) 'words'; [System.IO.File]::SetAttributes((Join-Path $f $rel), [System.IO.FileAttributes]'Hidden, System, ReadOnly') }
         [System.IO.File]::SetAttributes((Join-Path $f 'hidden'), [System.IO.FileAttributes]'Hidden, Directory') } }
    @{ What = 'a folder with no mark in a marked one'; Only = $true; Sub = 'inner'; Forced = $noMark; Make = { param($f) Add-File (Join-Path $f $markName) 'a mark'; Add-File (Join-Path $f 'inner/words.txt') 'words' } }
    @{ What = 'a folder with a mark only further down'; Only = $true; Forced = $noMark; Make = { param($f) Add-OldExport $f; Add-File (Join-Path $f "bin/$markName") 'a mark' } }
    @{ What = 'a link to a folder with no mark'; Only = $true; Forced = $noMark; Make = { param($f) [System.IO.Directory]::Delete($f); $null = Add-Link $f (Join-Path $pen 'outer/rin') } }
  )
  if ($IsWin) {
    # Names another program can make and Windows reads as others: `mark.` as `mark`, `.. ` as the folder it is in.
    $folders += @{ What = 'a folder whose mark has a dot or a space after it'; Only = $true; Forced = $noMark
                   Make = { param($f) Add-OldExport $f; foreach ($end in '.', ' ') { $odd.Add((Join-Path $f "$markName$end")); [System.IO.File]::WriteAllText((Get-Raw $odd[-1]), 'words') } } }
    $folders += @{ What = 'a folder whose mark is a stream of it'; Only = $true; Forced = $noMark; Make = { param($f) Add-OldExport $f; [System.IO.File]::WriteAllText("${f}:$markName", 'words') } }
    foreach ($name in '.. ', 'bin.') {
      $folders += @{ What = "a marked export with a folder named '$name' in it"; Only = $true; Forced = "holds '$name'"; Name = $name
                     Make = { param($f) Add-OldExport $f; Add-File (Join-Path $f $markName) 'a mark'; $odd.Add((Join-Path $f $case.Name)); $null = [System.IO.Directory]::CreateDirectory((Get-Raw $odd[-1])) } }
    }
    # Further down no name is asked about: the removal walks there by the folders' own names. Read as Windows
    # reads them, these three would be climbs, as far as $pen/outer.
    $folders += @{ What = 'a marked export with folders named ''.. '' further down in it'; Only = $true; Forced = ''
                   Make = { param($f)
                     Add-OldExport $f; Add-File (Join-Path $f $markName) 'a mark'
                     $deep = Join-Path $f 'bin'
                     foreach ($step in 1..3) { $deep = "$deep\.. "; $odd.Insert(0, $deep); $null = [System.IO.Directory]::CreateDirectory((Get-Raw $deep)) }
                     $odd.Insert(0, "$deep\words.txt"); [System.IO.File]::WriteAllText((Get-Raw $odd[0]), 'words') } }
  }
  $odd = New-Object System.Collections.Generic.List[string]
  # A link to a file, which Windows lets only some accounts make.
  $fileLink = Join-Path $linkDir 'to-mark'
  try { $null = [System.IO.File]::CreateSymbolicLink($fileLink, (Join-Path $elsewhereMark $markName)); [System.IO.File]::Delete($fileLink); $canLinkFiles = $true } catch { $canLinkFiles = $false }
  if ($canLinkFiles) {
    $folders += @{ What = 'a folder whose mark is a link to a mark'; Plain = $noMark; Forced = $noMark
                   Make = { param($f) Add-OldExport $f; $null = [System.IO.File]::CreateSymbolicLink((Join-Path $f $markName), (Join-Path $elsewhereMark $markName)) } }
  }
  else { Write-Host '  note  this account may not make a link to a file: the case of a mark that is one is not run' }
  $number = 0
  foreach ($case in $folders) {
    foreach ($force in $(if ($case.Only) { $true } else { $false, $true })) {
      $label = "$($case.What)$(if ($force) { ', -Force' })"
      $folder = Join-Path $sdks "$(($number++))"
      New-Item -ItemType Directory -Force -Path $folder | Out-Null
      & $case.Make $folder
      if ($case.Sub) { $folder = Join-Path $folder $case.Sub }
      $was = Get-PenState
      $run = Invoke-Exporter $worksExporter $caller (@('-Out', $folder) + @(if ($force) { '-Force' }))
      $refusal = if ($force) { $case.Forced } else { $case.Plain }
      if ($refusal) {
        $bare = Get-Bare $run.Output
        Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare "$folder $refusal")) -and -not $bare.Contains($wentOn)) "refused, naming it: $label"
        Check (Test-Same $was (Get-PenState)) "and nothing was made, changed or removed: $label"
      }
      else { Check (Test-Replaced $run $folder $was) "replaced, its mark there before anything else and nothing outside it touched: $label" }
      # The odd names go by their raw ones, each a file or an empty folder made above.
      foreach ($at in $odd) { if ([System.IO.File]::Exists((Get-Raw $at))) { [System.IO.File]::Delete((Get-Raw $at)) } elseif ([System.IO.Directory]::Exists((Get-Raw $at))) { [System.IO.Directory]::Delete((Get-Raw $at)) } }
      $odd.Clear()
    }
  }

  # The mark is asked of the folder whatever it is called. A drive or a share is $pen's by the name in it,
  # as above; the relative one climbs to $pen/outer from the caller's folder, and no higher from any other.
  $named = Join-Path $sdks 'named'
  Add-OldExport $named
  $marked = Join-Path $sdks 'marked'
  $below = "$(Split-Path $pen -Leaf)\outer\sdks"
  $names = @(
    @{ What = 'a relative path'; Out = '../../sdks/named'; Seen = $named }
    @{ What = 'a path with a separator after it'; Out = "$named$slash"; Seen = "$named$slash" }
    @{ What = 'a relative path, marked'; Out = '../../sdks/marked' }
  )
  if ($IsWin) {
    $names += @{ What = 'another case'; Out = $named.ToUpperInvariant(); Seen = $named.ToUpperInvariant() }
    $names += @{ What = 'the name of its index stream'; Out = "${named}:`$I30:`$INDEX_ALLOCATION"; Refusal = 'could not be followed to where it leads' }
    $names += @{ What = 'a \\?\ path'; Out = "\\?\$named"; Seen = $named }
    $names += @{ What = 'a \\?\ path, marked'; Out = "\\?\$marked" }
    if ($letter) {
      $more = @('-Exporter', $worksExporter, '-Letter', "$letter", '-Folder', (Split-Path $pen -Parent))
      $names += @{ What = 'a PowerShell drive'; Out = "${letter}:\$below\named"; Seen = $named; Script = $byDrive; More = $more }
      $names += @{ What = 'a PowerShell drive, marked'; Out = "${letter}:\$below\marked"; Script = $byDrive; More = $more }
    }
    $share = '\\localhost\' + $named.Substring(0, 1) + '$' + $named.Substring(2)
    if (Test-Path -LiteralPath $share -PathType Container) { $names += @{ What = 'a share'; Out = $share; Seen = $share } }
  }
  foreach ($case in $names) {
    $refusal = if ($case.Refusal) { $case.Refusal } elseif ($case.Seen) { "$($case.Seen) $noMark" } else { '' }
    if (-not $refusal) { Add-File (Join-Path $marked $markName) 'a mark'; Add-File (Join-Path $marked 'bin/old.txt') 'old' }
    $was = Get-PenState
    $run = Invoke-Exporter $(if ($case.Script) { $case.Script } else { $worksExporter }) $caller (@('-Out', $case.Out) + @(if ($case.More) { $case.More }) + @('-Force'))
    if ($refusal) {
      Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains((Get-Bare $refusal)) -and (Test-Same $was (Get-PenState))) "a folder with no mark is refused and untouched by $($case.What), -Force"
    }
    else { Check (Test-Replaced $run $marked $was) "an export is replaced by $($case.What), -Force" }
  }

  # -Zip replaces a file and never a folder, and is nowhere the output is.
  $beside = Join-Path $sdks 'beside'
  Add-File (Join-Path $beside 'words.txt') 'words'
  Add-File "$beside.zip" 'an old zip'
  foreach ($case in @(@{ What = 'a folder'; Zip = $beside; Says = 'is a folder' }, @{ What = 'the output'; Zip = (Join-Path $sdks 'zipped'); Says = 'is the output' },
                      @{ What = 'in the output'; Zip = (Join-Path $sdks 'zipped/sdk.zip'); Says = 'is inside the output' }, @{ What = 'the folder that holds the output'; Zip = $sdks; Says = 'holds the output' })) {
    $was = Get-PenState
    $run = Invoke-Exporter $worksExporter $caller @('-Out', (Join-Path $sdks 'zipped'), '-Zip', $case.Zip, '-Force')
    Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains((Get-Bare $case.Says)) -and (Test-Same $was (Get-PenState))) "a zip that is $($case.What) is refused before anything is written"
  }
  $run = Invoke-Exporter $worksExporter $caller @('-Out', $beside, '-Zip', "$beside.zip", '-Force')
  Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains((Get-Bare "$beside $noMark"))) 'and an old one beside the output, by its name, is not, -Force'

  # Nor is it any file (T488): one that is there goes with -Force alone and only by a name that ends in .zip,
  # and a new one has that name too. With -Force each refusal is asked over an old export, and without for an
  # output not there yet, so with the refusal broken the one is emptied or the other made, and that is seen.
  # No run here gets as far as the zip, which is written last: that it is written needs a build, below.
  $zips = Join-Path $pen 'outer/zips'
  $older = Join-Path $sdks 'zip-older'
  $fresh = Join-Path $sdks 'zip-fresh'
  Add-OldExport $older
  Add-File (Join-Path $older $markName) 'a mark'
  $joiner = [char]0x200D  # drawn as nothing, and to a comparison by a language's rules it is nothing
  $accent = [char]0x301
  $oldZip = Join-Path $zips 'old.zip'
  $thesis = Join-Path $zips 'thesis.txt'
  foreach ($name in 'old.zip', 'LOUD.ZIP', 'thesis.txt', 'thesis.zip.txt', 'thesis.zipped', "odd.z${joiner}ip", "odd.zip$joiner", "odd.${accent}zip", "odd.z${accent}ip", 'folder.zip/words.txt', 'target/words.txt') { Add-File (Join-Path $zips $name) "kept: $name" }
  $null = Add-Link (Join-Path $zips 'link.zip') (Join-Path $zips 'target')
  $nowhere = Join-Path $zips 'nowhere'
  New-Item -ItemType Directory -Force -Path $nowhere | Out-Null
  $null = Add-Link (Join-Path $zips 'lost.zip') $nowhere
  [System.IO.Directory]::Delete($nowhere)
  $noZip = 'does not end in .zip'
  $oddly = Join-Path $zips 'odd.'
  $refused = @(
    @{ What = 'an old zip'; Zip = $oldZip; Plain = 'is already there; -Force replaces it' }
    @{ What = 'a file of another name'; Zip = $thesis; Plain = $noZip; Forced = $noZip }
    @{ What = 'a new file with no ending'; Zip = (Join-Path $zips 'new'); Plain = $noZip; Forced = $noZip }
    @{ What = 'a new file of another ending, .zip before it'; Zip = (Join-Path $zips 'new.zip.txt'); Forced = $noZip }
    @{ What = 'a file with .zip before its ending'; Zip = "$thesis".Replace('.txt', '.zip.txt'); Forced = $noZip }
    @{ What = 'a file whose ending begins with zip'; Zip = "$thesis".Replace('.txt', '.zipped'); Forced = $noZip }
    # What a run says goes through its console's characters, so of these the name's beginning is looked for.
    @{ What = 'a file with a joiner in its .zip'; Zip = "${oddly}z${joiner}ip"; Named = $oddly; Forced = $noZip }
    @{ What = 'a file with a joiner after its .zip'; Zip = "${oddly}zip$joiner"; Named = $oddly; Forced = $noZip }
    @{ What = 'a file with a joining accent after its dot'; Zip = "${oddly}${accent}zip"; Named = $oddly; Forced = $noZip }
    @{ What = 'a file with a joining accent after its z'; Zip = "${oddly}z${accent}ip"; Named = $oddly; Forced = $noZip }
    @{ What = 'an old zip, a dot after it'; Zip = "$oldZip."; Forced = $noZip }
    @{ What = 'an old zip, a space after it'; Zip = "$oldZip "; Forced = $noZip }
    @{ What = 'an old zip, a separator after it'; Zip = "$oldZip$slash"; Forced = $noZip }
    @{ What = 'a folder called .zip'; Zip = (Join-Path $zips 'folder.zip'); Plain = 'is a folder'; Forced = 'is a folder' }
    @{ What = 'a link called .zip'; Zip = (Join-Path $zips 'link.zip'); Plain = 'is a link'; Forced = 'is a link' }
    @{ What = 'a link called .zip that leads nowhere'; Zip = (Join-Path $zips 'lost.zip'); Forced = 'is a link' }
    @{ What = 'a file in a file'; Zip = (Join-Path $oldZip 'sdk.zip'); Forced = 'can have no folder made for it' }
    @{ What = 'an old zip by a path from the caller''s folder that climbs'; Zip = "..$slash..${slash}zips${slash}old.zip"; Named = $oldZip; Plain = 'is already there; -Force replaces it' }
  )
  if ($canLinkFiles) {
    $null = [System.IO.File]::CreateSymbolicLink((Join-Path $zips 'file-link.zip'), $oldZip)
    $refused += @{ What = 'a link to an old zip'; Zip = (Join-Path $zips 'file-link.zip'); Forced = 'is a link' }
  }
  if ($IsWin) {
    Add-File (Join-Path $zips 'read-only.zip') 'kept'
    [System.IO.File]::SetAttributes((Join-Path $zips 'read-only.zip'), $readOnly)
    $noName = 'has a name Windows does not take as it is written'
    $refused += @(
      @{ What = 'an old zip in another case'; Zip = (Join-Path $zips 'OLD.zip'); Plain = 'is already there; -Force replaces it' }
      @{ What = 'an old zip by a \\?\ path'; Zip = "\\?\$oldZip"; Named = $oldZip; Plain = 'is already there; -Force replaces it' }
      @{ What = 'a read-only zip'; Zip = (Join-Path $zips 'read-only.zip'); Forced = 'is read-only' }
      @{ What = 'a stream of an old zip'; Zip = "${oldZip}:words"; Forced = 'could not be followed to where it leads' }
      @{ What = 'a stream called .zip of a file of another name'; Zip = "${thesis}:words.zip"; Forced = 'could not be followed to where it leads' }
      # Before Windows 11 a device in whatever folder, so there it is no path to follow.
      @{ What = 'a device''s name'; Zip = (Join-Path $zips 'Con.v1.zip'); Forced = $noName, 'could not be followed to where it leads' }
      @{ What = 'in a folder of a device''s name'; Zip = (Join-Path $zips 'aux/sdk.zip'); Forced = $noName }
      @{ What = 'in a folder whose name ends in a space'; Zip = "$zips\new \sdk.zip"; Forced = $noName }
      @{ What = 'a name with a character none may have'; Zip = "$zips\what?.zip"; Forced = $noName }
      # To a comparison by a language's rules that character is nothing, and the name `..`, which is none to refuse.
      @{ What = 'in a folder called .. and a character none may have'; Zip = "$zips\..$([char]1)\sdk.zip"; Named = "$zips\.."; Forced = $noName }
      @{ What = 'a name longer than one may be'; Zip = "$zips\$('k' * 256).zip"; Forced = $noName })
    # The short name Windows gives thesis.zipped, where the drive has such names: it ends in .ZIP.
    $short = Join-Path $zips 'THESIS~1.ZIP'
    if (Test-Path -LiteralPath $short) {
      $refused += @{ What = 'the short name of a file that ends in .zipped'; Zip = $short; Forced = $noZip }
      $refused += @{ What = 'that short name by a \\?\ path'; Zip = "\\?\$short"; Forced = $noZip }
    }
    else { Write-Host '  note  this drive keeps no short names: the case of a zip by one is not run' }
  }
  foreach ($case in $refused) {
    foreach ($force in @(if ($case.Plain) { $false }) + @(if ($case.Forced) { $true })) {
      $was = Get-PenState
      # Beside the comparison of names and bytes, when each file was written and what is set on it.
      $times = Get-Times $zips, $older
      $label = "a zip that is $($case.What)$(if ($force) { ', -Force over an export' })"
      $run = Invoke-Exporter $worksExporter $caller (@('-Out', $(if ($force) { $older } else { $fresh }), '-Zip', $case.Zip) + @(if ($force) { '-Force' }))
      $bare = Get-Bare $run.Output
      $says = @($(if ($force) { $case.Forced } else { $case.Plain }) | Where-Object { $bare.Contains((Get-Bare $_)) })
      $named = $bare.Contains((Get-Bare "the zip $(if ($case.Named) { $case.Named } else { $case.Zip })"))
      Check ($run.Code -eq 2 -and $says.Count -gt 0 -and $named -and -not $bare.Contains($wentOn)) "refused, naming it: $label"
      # Both asked whatever the first says, so that a failure names what differs in either.
      $same = Test-Same $was (Get-PenState)
      $sameTimes = Test-Same $times (Get-Times $zips, $older)
      Check ($same -and $sameTimes) "and nothing was made, changed or removed: $label"
    }
  }
  # And what only looks like one of those is taken: the export goes on to where every export here stops.
  $taken = @(
    @{ What = 'an old zip'; Zip = $oldZip; Force = $true }
    @{ What = 'an old zip in capitals'; Zip = (Join-Path $zips 'LOUD.ZIP'); Force = $true }
    @{ What = 'a new zip in new folders with names like refused ones'; Zip = (Join-Path $zips 'new.zip/console v1.2/com10.zip') }
    @{ What = 'a new zip with dots, brackets and accents in its name'; Zip = (Join-Path $zips "..[a] v1.2 $([char]0xE9)$accent.txt.zip") }
    @{ What = 'a new zip with nothing before its ending'; Zip = (Join-Path $zips '.zip') }
  )
  if ($IsWin) { $taken += @{ What = 'an old zip in another case, by a \\?\ path'; Zip = "\\?\$zips\OLD.zip"; Force = $true } }
  $number = 0
  foreach ($case in $taken) {
    $to = if ($case.Force) { $older } else { "$fresh-$(($number++))" }
    $was = Get-PenState
    $run = Invoke-Exporter $worksExporter $caller (@('-Out', $to, '-Zip', $case.Zip) + @(if ($case.Force) { '-Force' }))
    Check ((Test-Path -LiteralPath $to) -and (Test-Replaced $run $to $was)) "not refused, and nothing touched but the output: a zip that is $($case.What)$(if ($case.Force) { ', -Force over an export' })"
  }

  # An export that stopped part way, by the exporter's own doing: its mark is there, so it is replaced.
  $halfWay = Join-Path $sdks 'half-way'
  $run = Invoke-Exporter $worksExporter $caller @('-Out', $halfWay)
  Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains($wentOn) -and (Test-Path -LiteralPath (Join-Path $halfWay $markName) -PathType Leaf)) 'an export stopped part way carries the mark'
  Add-File (Join-Path $halfWay 'include/half.h') 'half'
  $was = Get-PenState
  $run = Invoke-Exporter $worksExporter $caller @('-Out', $halfWay)
  Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains((Get-Bare '-Force replaces it')) -and (Test-Same $was (Get-PenState))) 'it is not replaced without -Force'
  $run = Invoke-Exporter $worksExporter $caller @('-Out', $halfWay, '-Force')
  Check (Test-Replaced $run $halfWay $was) 'and is with it'

  # A removal that stopped part way, at a file a program holds open. sdk.json goes first, so what is left
  # is never taken for an SDK (T458), and the mark last, so the next -Force may finish the job.
  if ($IsWin) {
    $held = Join-Path $sdks 'held'
    Add-OldExport $held
    Add-File (Join-Path $held $markName) 'a mark'
    $was = Get-PenState
    $open = [System.IO.File]::Open((Join-Path $held 'sdk.json'), 'Open', 'Read', 'None')
    try { $run = Invoke-Exporter $worksExporter $caller @('-Out', $held, '-Force') } finally { $open.Dispose() }
    Check ($run.Code -ne 0 -and -not (Get-Bare $run.Output).Contains($wentOn) -and (Test-Same $was (Get-PenState))) 'a removal starts at sdk.json: stopped there, by a program that holds it, nothing has gone'
    # The last name in the folder, so that every other had its turn before it, in the folder's own order.
    $lastFile = Join-Path $held 'zz.txt'
    Add-File $lastFile 'the last'
    $open = [System.IO.File]::Open($lastFile, 'Open', 'Read', 'None')
    try { $run = Invoke-Exporter $worksExporter $caller @('-Out', $held, '-Force') } finally { $open.Dispose() }
    $left = @(Get-ChildItem -LiteralPath $held -Force | ForEach-Object { $_.Name } | Sort-Object) -join '|'
    Check ($run.Code -ne 0 -and -not (Get-Bare $run.Output).Contains($wentOn) -and $left -ceq "$markName|zz.txt") "stopped at the last file it leaves that one and the mark (left $left)"
    $run = Invoke-Exporter $worksExporter $caller @('-Out', $held, '-Force')
    Check (Test-Replaced $run $held $was) 'and the next -Force replaces what it left'
  }

  # A caller that stands in the folder is refused before anything goes, whichever of its two places it is:
  # the session's location or the process's directory, which part once a session has moved.
  $stood = Join-Path $sdks 'stood'
  Add-OldExport $stood
  Add-File (Join-Path $stood $markName) 'a mark'
  $toStood = Add-Link (Join-Path $linkDir 'to-stood') $stood
  $moved = Join-Path $caller 'moved.ps1'
  [System.IO.File]::WriteAllText($moved, @'
param([string]$Exporter, [string]$Session, [string]$Process, [string]$Out, [switch]$Force)
if ($Session) { Set-Location -LiteralPath $Session }
if ($Process) { [Environment]::CurrentDirectory = $Process }
& $Exporter -Out $Out -Force:$Force
exit $LASTEXITCODE
'@)
  $places = @(
    @{ What = 'in it'; From = $stood; Says = 'is' }
    @{ What = 'in a folder of it'; From = (Join-Path $stood 'bin'); Says = 'is inside' }
    @{ What = 'in it, which it names `.`'; From = $stood; Out = '.'; Says = 'is' }
    @{ What = 'in a folder of it, which it names `..`'; From = (Join-Path $stood 'bin'); Out = '..'; Says = 'is inside' }
    @{ What = 'in it by a link'; From = $toStood; Says = 'is' }
    @{ What = 'in it, the output given by a link'; From = (Join-Path $stood 'bin'); Out = $toStood; Says = 'is inside' }
    @{ What = 'in it by the session''s location alone'; Session = (Join-Path $stood 'bin'); Says = 'is inside' }
    @{ What = 'in it by the process''s directory alone'; Process = (Join-Path $stood 'bin'); Says = 'is inside' }
  )
  $was = Get-PenState
  foreach ($case in $places) {
    $asked = @('-Out', $(if ($case.Out) { $case.Out } else { $stood }), '-Force')
    $run = if ($case.From) { Invoke-Exporter $worksExporter $case.From $asked }
           elseif ($case.Session) { Invoke-Exporter $moved $caller (@('-Exporter', $worksExporter, '-Session', $case.Session) + $asked) }
           else { Invoke-Exporter $moved $caller (@('-Exporter', $worksExporter, '-Process', $case.Process) + $asked) }
    $bare = Get-Bare $run.Output
    Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare "$($case.Says) the output")) -and $bare.Contains((Get-Bare 'run it from a folder outside')) -and -not $bare.Contains($wentOn)) "refused, a caller that stands $($case.What)"
    Check (Test-Same $was (Get-PenState)) "and nothing was made, changed or removed: a caller $($case.What)"
  }
  # A caller in a link the output holds. On Windows a process keeps the link's name for the folder it is
  # in, so by that name it stands in the output and is refused. Elsewhere it stands where the link leads
  # and never learns the link's name: that place is outside the output, there is nothing to refuse, and
  # the two checks of the refusal are Windows' alone. There the exporter is told of a build that is not
  # there, the first thing it asks after the caller: it stops at that, past the caller and before it
  # empties anything. Each case has an output of its own, so what one breaks the next does not meet.
  $noBuild = Join-Path $sdks 'no-build'
  foreach ($case in @(@{ What = 'in a link of it that leads out of it'; Link = 'to-repo' }
                      # By where it leads this one holds the output, and by its own name it is inside it.
                      @{ What = 'in a link of it to a folder that holds it'; Link = 'to-above'; To = (Join-Path $pen 'outer') })) {
    $linked = Join-Path $sdks "stood-$($case.Link)"
    Add-OldExport $linked
    Add-File (Join-Path $linked $markName) 'a mark'
    if ($case.To) { $null = Add-Link (Join-Path $linked $case.Link) $case.To }
    $was = Get-PenState
    $run = Invoke-Exporter $worksExporter (Join-Path $linked $case.Link) (@('-Out', $linked, '-Force') + @(if (-not $IsWin) { '-BuildDir', $noBuild }))
    $bare = Get-Bare $run.Output
    if ($IsWin) {
      Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare 'is inside the output')) -and $bare.Contains((Get-Bare 'run it from a folder outside')) -and -not $bare.Contains($wentOn)) "refused, a caller that stands $($case.What)"
      Check (Test-Same $was (Get-PenState)) "and nothing was made, changed or removed: a caller $($case.What)"
    }
    else {
      Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare "no $(Join-Path $noBuild 'game_modules/build_config.cmake'):")) -and -not $bare.Contains((Get-Bare 'the folder this runs from'))) "not refused, a caller that stands $($case.What), which is where the link leads"
      Check (Test-Same $was (Get-PenState)) "and the folder it stands in is as it was, and all else: a caller $($case.What)"
    }
  }
  # Beside it by a name that begins with its own, and above it, it stands in the way of nothing.
  $besideStood = Join-Path $sdks 'stood-beside'
  New-Item -ItemType Directory -Force -Path $besideStood | Out-Null
  $was = Get-PenState
  $run = Invoke-Exporter $worksExporter $besideStood @('-Out', $stood, '-Force')
  Check (Test-Replaced $run $stood $was) 'a caller beside it, its name longer by a word, is not refused'
  $run = Invoke-Exporter $worksExporter $sdks @('-Out', $stood, '-Force')
  Check (Test-Replaced $run $stood $was) 'nor is one in the folder that holds it'

  # An old export is lost only where the new one can follow: whatever can be told without starting a
  # program is told first. Each of these is taken away and put back.
  $kept = Join-Path $sdks 'kept'
  Add-OldExport $kept
  Add-File (Join-Path $kept $markName) 'a mark'
  $lacks = @(@{ What = 'a scene that is not there'; Scene = 'content/test-scenes/none.json'; Says = 'no scene content/test-scenes/none.json' }
             @{ What = 'a folder of headers its command lists'; Gone = $gm.GM_INCLUDES; Says = "lists $($gm.GM_INCLUDES), which does not exist" }
             @{ What = 'the schemas'; Gone = $gm.GM_SCHEMA_ROOT; Says = $gm.GM_SCHEMA_ROOT }) +
           @(@($treeFiles.Keys) + 'tools/lib/BoardPower.psm1' | ForEach-Object { @{ What = $_; Gone = (Join-Path $workRepo $_); Says = [System.IO.Path]::GetFullPath((Join-Path $workRepo $_)) } })
  foreach ($case in $lacks) {
    if ($case.Gone) { [System.IO.Directory]::Move($case.Gone, "$($case.Gone).away") }
    $was = Get-PenState
    $run = Invoke-Exporter $worksExporter $caller (@('-Out', $kept, '-Force') + @(if ($case.Scene) { '-Scenes', $case.Scene }))
    $bare = Get-Bare $run.Output
    Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare $case.Says)) -and -not $bare.Contains($wentOn) -and (Test-Same $was (Get-PenState))) "refused with the old export whole, -Force: the tree lacks $($case.What)"
    if ($case.Gone) { [System.IO.Directory]::Move("$($case.Gone).away", $case.Gone) }
  }
  # Nor does the export take away what it is made from: a build in the folder it would empty.
  $holder = Join-Path $sdks 'holder'
  Add-File (Join-Path $holder $markName) 'a mark'
  $inHolder = Join-Path $holder 'build'
  Copy-Item -LiteralPath $stub -Destination $inHolder -Recurse
  $was = Get-PenState
  $run = Invoke-Exporter $worksExporter $caller @('-Out', $holder, '-BuildDir', $inHolder, '-Force')
  Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains((Get-Bare "holds $inHolder")) -and (Test-Same $was (Get-PenState))) 'a marked folder that holds the build it is exported from is refused and untouched, -Force'

  # A scene names the kit the exporter generates, and by that name alone it is told where to write
  # (T484). The export ends once it has made the folder the kit would go to. By that folder a kit
  # that is accepted is seen, and one that climbs, in $pen like all else, if the refusal is broken.
  $kitted = Join-Path $sdks 'kitted'
  Add-OldExport $kitted
  Add-File (Join-Path $kitted $markName) 'a mark'
  # A way in from outside, which is no place inside the output by the kit's own words.
  $null = Add-Link (Join-Path $sdks 'way-in') $kitted
  # From the scene's folder in the export, content/scenes: two climbs are the output and three are $sdks.
  $kits = @(
    @{ What = 'climbs out of the output'; Kit = '../../../climbed/kit.json' }
    @{ What = 'climbs out by `\`'; Kit = '..\..\..\climbed\kit.json' }
    @{ What = 'goes down and climbs out'; Kit = 'kit/../../../../climbed/kit.json' }
    @{ What = 'climbs to a neighbour whose name begins with the output''s'; Kit = '../../../kitted2/kit.json' }
    # An accent that joins the separator before it, which a comparison by a language's rules then does not see.
    # What a run says goes through its console's characters, so of this one its climb is looked for.
    @{ What = 'climbs to a folder whose name begins with a joining accent'; Kit = "../../../$([char]0x301)climbed/kit.json"; Named = '../../../' }
    @{ What = 'is the output itself'; Kit = '../../../kitted' }
    @{ What = 'climbs by a name Windows reads as another'; Kit = '../../.. /climbed.json' }
    @{ What = 'is a whole path'; Kit = (Join-Path $sdks 'climbed/kit.json') }
    @{ What = 'is a whole path into the output'; Kit = (Join-Path $kitted 'content/kit/kit.json') }
    @{ What = 'begins at a drive''s root'; Kit = '/climbed/kit.json' }
    @{ What = 'names a drive'; Kit = 'Q:climbed/kit.json' }
    @{ What = 'names a provider'; Kit = "FileSystem::$(Join-Path $sdks 'climbed/kit.json')" }
    @{ What = 'names a share'; Kit = '\\localhost\none\climbed\kit.json' }
    @{ What = 'names a device'; Kit = "//?/$(Join-Path $sdks 'climbed/kit.json')" }
    @{ What = 'names a stream'; Kit = 'kit/kit.json:words' }
    @{ What = 'climbs out and in again by a link'; Kit = '../../../way-in/kits/kit.json' }
    @{ What = 'has a folder whose name ends in a dot'; Kit = 'kit./kit.json' }
    @{ What = 'has a device''s name in it'; Kit = 'aux/kit.json' }
    @{ What = 'has a device''s name with an ending in it'; Kit = 'kits/Nul.d/kit.json' }
    @{ What = 'has a character no name may have'; Kit = 'ki?t/kit.json' }
    @{ What = 'has a name longer than one may be'; Kit = "$('k' * 256)/kit.json" }
    @{ What = 'is longer than a path may be'; Kit = "$('kit/' * 9000)kit.json" }
    # Generated under kit.json and no other name, so the export would stop there with the old one gone.
    @{ What = 'has another file name than a generated one has'; Kit = 'kit/other.json' }
    @{ What = 'is the scene''s own folder'; Kit = '.' }
    # An old export's link is gone when the kit is made, so it leads nowhere: first, while it is there.
    @{ What = 'has the name of a link the old export holds'; Kit = '../../to-repo/kit.json'; Made = 'to-repo' }
    @{ What = 'is beside the scene'; Kit = 'kit/kit.json'; Made = 'content/scenes/kit' }
    @{ What = 'climbs and stays inside'; Kit = '../kits/one/kit.json'; Made = 'content/kits/one' }
    @{ What = 'has names that only look like refused ones'; Kit = "../..kits $([char]0xE9)/aux_parts v1.2/com10/console/kit.json"; Made = "content/..kits $([char]0xE9)/aux_parts v1.2/com10/console" }
  )
  # After \\?\ a `..` is a name to Windows and no climb, so by the text alone this one is inside.
  if ($IsWin) { $kits = @(@{ What = 'climbs out of an output given by a \\?\ path'; Kit = '../../../climbed/kit.json'; To = "\\?\$kitted" }) + $kits }
  for ($i = 0; $i -lt $kits.Count; $i++) {
    $case = $kits[$i]
    Add-File (Join-Path $workRepo "content/scenes/$i.json") (@{ ruins = @(@{ kit = $case.Kit }) } | ConvertTo-Json -Depth 4)
    # Over an old export with -Force; the first and those that are accepted to a folder not there yet too.
    $over = if ($case.To) { $case.To } else { $kitted }
    foreach ($to in @($over) + @(if ($i -eq 0 -or $case.Made) { Join-Path $sdks "unmade-$i" })) {
      $label = "a kit that $($case.What)$(if ($to -eq $over) { ', -Force over an export' })"
      $was = Get-PenState
      $run = Invoke-Exporter $worksExporter $caller (@('-Out', $to, '-Scenes', "content/scenes/$i.json") + @(if ($to -eq $over) { '-Force' }))
      $bare = Get-Bare $run.Output
      if ($case.Made) {
        Check ($run.Code -eq 2 -and $bare.Contains($wentOn) -and -not $bare.Contains('namesthekit') -and (Test-Path -LiteralPath (Join-Path $to $case.Made) -PathType Container) -and -not (Get-Item -LiteralPath (Join-Path $to $case.Made)).LinkType -and
               (Test-Same (Get-Outside $was $to) (Get-Outside (Get-PenState) $to))) "its folder is made in the output, nothing outside it touched: $label"
      }
      else {
        Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare "the scene content/scenes/$i.json names the kit $(if ($case.Named) { $case.Named } else { "$($case.Kit)," })"))) "refused, naming the scene and the kit: $label"
        Check (Test-Same $was (Get-PenState)) "and nothing was made, changed or removed: $label"
      }
    }
  }

  # A mark in the repository, in the folder that holds it or in a folder of it buys nothing: the
  # repository is asked about first. This stand-in has a build, so nothing else would stop the export.
  foreach ($f in @($workRepo, $works, (Join-Path $workRepo 'kept'))) { Add-File (Join-Path $f $markName) 'a mark'; Add-File (Join-Path $f 'sentinel.txt') "kept: $f" }
  $was = Get-PenState
  foreach ($case in @(@{ Out = $workRepo; Says = 'is' }, @{ Out = $works; Says = 'holds' }, @{ Out = (Join-Path $workRepo 'kept'); Says = 'is inside' })) {
    foreach ($force in $false, $true) {
      $label = "a marked folder that $($case.Says) the repository$(if ($force) { ', -Force' })"
      $run = Invoke-Exporter $worksExporter $caller (@('-Out', $case.Out) + @(if ($force) { '-Force' }))
      $bare = Get-Bare $run.Output
      Check ($run.Code -eq 2 -and $bare.Contains((Get-Bare "$($case.Says) the repository $workRepo;")) -and -not $bare.Contains($wentOn) -and -not $bare.Contains((Get-Bare '-Force replaces it'))) "refused as the repository: $label"
      Check (Test-Same $was (Get-PenState)) "and nothing was made, changed or removed: $label"
    }
  }

  # By a \\?\ path `kept.` is a folder of its own, which half of the cmdlets take for `kept` all the same.
  # Last, since a folder made by that name is one the comparison above cannot read.
  if ($IsWin) {
    $was = Get-PenState
    $run = Invoke-Exporter $worksExporter $caller @('-Out', "\\?\$kept.", '-Force')
    Check ($run.Code -eq 2 -and (Get-Bare $run.Output).Contains((Get-Bare 'could not be followed to where it leads')) -and -not [System.IO.Directory]::Exists("\\?\$kept.") -and (Test-Same $was (Get-PenState))) 'an output by a \\?\ path whose name ends in a dot is refused, and none is made'
  }

  # The comparison by itself, over names where nothing is: a drive's root, a share, and case.
  Import-Module (Join-Path $Root 'tools/lib/GameContent.psm1') -Force
  # It only reads, so a real drive or root of the same name is as safe here as none.
  $onWindows = @(@('Q:\', 'Q:\work\repo', 'holds'), @('Q:\work\REPO\x', 'q:/work/repo/', 'is inside'), @('Q:\work\repo.', 'Q:\work\repo', 'is'),
                 @('R:\work\repo', 'Q:\work\repo', $null), @('Q:\work\repo2', 'Q:\work\repo', $null), @('Q:\wor', 'Q:\work\repo', $null))
  $elsewhere = @(@('/', '/nowhere/repo', 'holds'), @('/nowhere/repo/x', '/nowhere/repo/', 'is inside'), @('/nowhere/REPO/x', '/nowhere/repo', $null))
  foreach ($n in $(if ($IsWin) { $onWindows } else { $elsewhere })) {
    $got = Get-PathOverlap -Path $n[0] -Root $n[1]
    Check ($got -ceq $n[2]) "$($n[0]) beside $($n[1]): $(if ($n[2]) { $n[2] } else { 'apart' }) (said $(if ($got) { $got } else { 'apart' }))"
  }
  # A name after \\?\ that Windows would read as another without it: a link called so is not looked at.
  foreach ($odd in $(if ($IsWin) { '\\?\Q:\work\link.', '\\?\Q:\work\link \sdk', '\\?\Q:\work\sdk\..\repo' })) {
    $threw = $false
    try { $null = Get-PathOverlap -Path $odd -Root 'Q:\work\repo' } catch { $threw = $true }
    Check $threw "'$odd' is no path to follow"
  }

  # ---- one script, two CTest tests (T489) -----------------------------------------------------------
  # This part needs neither the card nor the desktop, so its test holds no lock. Read from the
  # declarations as text, since no build is at hand here: a label is what gives a test its lock
  # (cmake/EngineTesting.cmake's finalize), and a -Part is what keeps the two from running one part twice.
  $declared = [System.IO.File]::ReadAllText((Join-Path $Root 'cmake/EngineTesting.cmake')) -replace '(?m)^\s*#.*$', '' -replace '\s+', ' '
  $scriptAt = '-File "${CMAKE_SOURCE_DIR}/tools/export-game-sdk.Tests.ps1"'
  $commands = @([regex]::Matches($declared, 'add_test\(NAME (\S+) COMMAND [^)]*?' + [regex]::Escape($scriptAt) + ' ([^)]*?) WORKING_DIRECTORY') | ForEach-Object { "$($_.Groups[1].Value): $($_.Groups[2].Value)" })
  Check (($commands -join ' | ') -ceq 'tools.game_sdk_refusals: -Part refusals | tools.game_sdk: -Part build -BuildDir "${CMAKE_BINARY_DIR}"') "CTest runs each part of this script once: $($commands -join ' | ')"
  $given = @([regex]::Matches($declared, 'set_(tests_properties|property)\([^)]*?\btools\.game_sdk_refusals\b[^)]*\)') | ForEach-Object { $_.Value })
  Check (($given -join ' | ') -ceq 'set_tests_properties(tools.game_sdk_refusals PROPERTIES LABELS "tools")') "and the refusals' test has the label tools and nothing else, so no lock: $($given -join ' | ')"
  # The selection, by this script started again. Last in this part, so that a -Part build that ran the
  # refusals would be ended by its timeout before it came here and started another.
  $only = Invoke-Exporter $PSCommandPath $caller @('-Part', 'build', '-BuildDir', $caller)
  Check ($only.Code -eq 0 -and $only.Output -match 'tools\.game_sdk: not run: ' -and $only.Output -notmatch '(?m)^  (ok|FAIL) ') "-Part build runs none of the refusals: $(($only.Output -split '\r?\n')[0])"
  $none = Invoke-Exporter $PSCommandPath $caller @()
  Check ($none.Code -eq 2 -and $none.Output -match '-Part all needs -BuildDir') 'and a run of everything that names no build is refused, not passed'
}
catch { $failures.Add("exception: $($_.Exception.Message) at $($_.ScriptStackTrace)") }
if ($failures.Count -gt 0) {
  Write-Host ("tools.game_sdk_refusals: {0} of {1} checks failed, and nothing after them was run; the scratch directory is kept at {2}" -f $failures.Count, $checks, $pen) -ForegroundColor Red
  foreach ($f in $failures) { Write-Host "  - $f" -ForegroundColor Red }
  exit 1
}
if ($KeepTemp) { Write-Host "kept: $pen" }
else {
  # The links by themselves first, each deleted as a link; then the one folder this script made.
  # Off Windows a link is a file to delete, and the two that lead nowhere are no directory to .NET there.
  # One in a folder an export replaced has gone with it.
  foreach ($at in $links) { if ([int][System.IO.DirectoryInfo]::new($at).Attributes -eq -1) { continue }; if ($IsWin) { [System.IO.Directory]::Delete($at) } else { [System.IO.File]::Delete($at) } }
  $made = Get-Item -LiteralPath $pen -Force
  if ($made.Name -match '^engine-sdk-out-test-[0-9a-f]{32}$' -and -not ($made.Attributes -band [System.IO.FileAttributes]::ReparsePoint)) {
    Remove-Item -LiteralPath $pen -Recurse -Force -ErrorAction SilentlyContinue
  }
}
Write-Host ('tools.game_sdk_refusals: {0} checks passed in {1} s that an export never writes over the repository, with no build' -f $checks, [int]((Get-Date) - $penStarted).TotalSeconds)
}   # the refusals end here
if ($Part -eq 'refusals') { exit 0 }

# ---- what needs a build ---------------------------------------------------------------------------

if (-not $IsWin) {
  Write-Host 'tools.game_sdk: not run: an exported game SDK covers Windows only (docs/game-authoring.md)'
  exit 0
}
$config = Join-Path $BuildDir 'game_modules/build_config.cmake'
if (-not (Test-Path -LiteralPath $config -PathType Leaf)) {
  Write-Host "tools.game_sdk: not run: $BuildDir was configured without the hotload capability, so it builds no game module and exports no SDK"
  exit 0
}
$preset = Split-Path $BuildDir -Leaf

$scratch = Join-Path ([System.IO.Path]::GetTempPath()) ("engine-game-sdk-test-" + [System.Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $scratch | Out-Null
$started = Get-Date
$sdk = Join-Path $scratch 'sdk'
$repo = Join-Path $scratch 'game'
$name = 'sdk_test'
# The notices the SDK carries and a package made from it takes along (T458, docs/ci/package-notices.md).
Import-Module (Join-Path $PSScriptRoot 'lib/ThirdPartyNotices.psm1') -Force

try {
  # ---- the template's launches name a derived-data root inside the game repository (T119) --------
  # An SDK's host runs outside any checkout, so a launch that names no root writes beside each
  # scene (docs/game-authoring.md, "Where a game's derived data goes"). Every script of the template
  # that starts a host or the SDK's runner names one under the repository (`$here`); the package's
  # run.cmd names one inside its folder; a host started from the README's command lines names one.
  $template = Join-Path $Root 'templates/game-repo'
  $launchers = @()
  foreach ($file in Get-ChildItem -LiteralPath $template -Recurse -File -Filter '*.ps1') {
    $code = @(Get-Content -LiteralPath $file.FullName | Where-Object { $_ -notmatch '^\s*#' })
    $starts = @($code | Where-Object { $_ -match '^\s*&' -and $_ -match 'run-game\.ps1|bin[/\\]engine-(view|host|editor|mcp)' })
    if ($starts.Count -eq 0) { continue }
    $launchers += $file.Name
    $text = $code -join "`n"
    $named = ($text -match 'Ddc\s*=\s*\(Join-Path\s+\$here\s+''ddc''\)') -or ($text -match '--ddc''?\s*,?\s*\(?Join-Path\s+\$here')
    Check $named "templates/game-repo/$($file.Name) starts a host and names a derived-data root inside the repository"
  }
  Check ($launchers -contains 'run.ps1') 'the template has a launch to check (run.ps1)'
  $packer = Get-Content -LiteralPath (Join-Path $Root 'tools/package-game.ps1') -Raw
  Check ($packer -match '''--ddc'', ''\{dir\}\\ddc''') "the package's run.cmd names --ddc inside its own folder (tools/package-game.ps1)"
  $fenced = $false
  $bare = @()
  foreach ($line in Get-Content -LiteralPath (Join-Path $template 'README.md')) {
    if ($line -match '^```') { $fenced = -not $fenced; continue }
    $command = ($line -split '#', 2)[0]  # a command line's own words, not its comment
    if ($fenced -and $command -match '(^|[\s/\\])engine-(view|host|editor|mcp)(\.exe)?(\s|$)' -and $command -notmatch '--ddc') { $bare += $line.Trim() }
  }
  Check ($bare.Count -eq 0) "the template's README starts no host without --ddc: $($bare -join ' | ')"

  # ---- export -----------------------------------------------------------------------------------
  $t = Get-Date
  # The zip of it goes into a folder not there yet, and the second export's over a file that is no archive,
  # so that the one that is there afterwards is the second's (T488).
  $sdkZip = Join-Path $scratch 'zips/new/sdk.zip'
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  function Get-ZipEntries([string]$at) {
    try { $archive = [System.IO.Compression.ZipFile]::OpenRead($at) } catch { return }
    try { return @($archive.Entries | ForEach-Object { $_.FullName.Replace('\', '/') }) } finally { $archive.Dispose() }
  }
  $export = Run (Join-Path $Root 'tools/export-game-sdk.ps1') @('-Preset', $preset, '-BuildDir', $BuildDir, '-Out', $sdk, '-Zip', $sdkZip)
  Check ($export.Code -eq 0) "export-game-sdk exits 0 ($([int]((Get-Date) - $t).TotalSeconds) s): $($export.Output.Substring(0, [Math]::Min(300, $export.Output.Length)))"
  $entries = @(Get-ZipEntries $sdkZip)
  Check ($entries -ccontains 'sdk/sdk.json' -and $entries -ccontains "sdk/$markName") "-Zip writes the SDK's zip where there was none, and its folder ($($entries.Count) entries)"
  [System.IO.File]::WriteAllText($sdkZip, 'an old zip')
  # The finished export keeps its mark, so a later one may replace it (T481): what is checked from here
  # on is the second, written with -Force over the first and a file the first did not have.
  Check (Test-Path -LiteralPath (Join-Path $sdk $markName) -PathType Leaf) 'the finished SDK carries the export''s mark'
  $stray = Join-Path $sdk 'include/stray.h'
  Set-Content -LiteralPath $stray 'stray'
  $again = Run (Join-Path $Root 'tools/export-game-sdk.ps1') @('-Preset', $preset, '-BuildDir', $BuildDir, '-Out', $sdk)
  Check ($again.Code -eq 2 -and (Test-Path -LiteralPath $stray)) 'a second export onto it is refused without -Force'
  $t = Get-Date
  $again = Run (Join-Path $Root 'tools/export-game-sdk.ps1') @('-Preset', $preset, '-BuildDir', $BuildDir, '-Out', $sdk, '-Zip', $sdkZip, '-Force')
  Check ($again.Code -eq 0 -and -not (Test-Path -LiteralPath $stray)) "and replaces it with -Force ($([int]((Get-Date) - $t).TotalSeconds) s): $($again.Output.Substring(0, [Math]::Min(300, $again.Output.Length)))"
  $entries = @(Get-ZipEntries $sdkZip)
  Check ($entries -ccontains 'sdk/sdk.json' -and $entries -cnotcontains 'sdk/include/stray.h') "and the file its -Zip names with it ($($entries.Count) entries)"
  foreach ($rel in @($markName, 'sdk.json', 'README.md', 'LICENSE', 'NOTICE', 'third_party/LICENSES.md', 'third_party/licenses/index.json',
                     'tools/lib/ThirdPartyNotices.psm1', 'tools/lib/LicenseCheck.psm1', 'bin/engine-view.exe', 'bin/schemac.exe',
                     'bin/engine-content.exe', 'bin/engine-host.exe', 'bin/engine-cli.exe', 'shell/index.html', 'bin/game/walk_poc.dll',
                     'cmake/build_config.cmake', 'cmake/EngineGameModuleBuild.cmake',
                     'include/foundation/hotload/module_abi.h', 'include/core/base/types.h', 'schemas/README.md',
                     'content/test-scenes/desert-endless/scene.json', 'content/test-scenes/ruins-walk/kit/kit.json',
                     'content/sessions/walk-synthetic.jsonl', 'tools/build-module.ps1', 'tools/run-game.ps1',
                     'tools/package-game.ps1', 'tools/lib/GameContent.psm1', 'tools/session-power.ps1',
                     'tools/lib/BoardPower.psm1')) {
    Check (Test-Path -LiteralPath (Join-Path $sdk $rel) -PathType Leaf) "the SDK has $rel"
  }
  Check (-not (Test-Path -LiteralPath (Join-Path $sdk 'include/foundation/hotload/src'))) 'and nothing from a src/ directory'
  # ---- the licences (T458) ------------------------------------------------------------------------
  $missing = @(Test-ThirdPartyNotices -Folder $sdk)
  Check ($missing.Count -eq 0) "the SDK holds the engine's licence and the licence text of every component its build has: $($missing -join ' | ')"
  # A build in the exporter's shape whose cache says a listed component was fetched and whose folder
  # of it is empty: refused before anything is written, over a whole SDK with -Force included. The
  # programs are never started, so they are a few bytes.
  $fake = Join-Path $scratch "no-licence/$preset"
  foreach ($rel in @('bin/engine-view.exe', 'bin/engine-content.exe', 'bin/engine-host.exe', 'bin/engine-cli.exe', 'bin/game/walk_poc.dll', 'shell/index.html')) {
    New-Item -ItemType Directory -Force -Path (Split-Path (Join-Path $fake $rel) -Parent) | Out-Null
    Set-Content -LiteralPath (Join-Path $fake $rel) -Value 'not a program'
  }
  New-Item -ItemType Directory -Force -Path (Join-Path $fake 'game_modules'), (Join-Path $fake '_deps/doctest-src') | Out-Null
  Copy-Item -LiteralPath $config -Destination (Join-Path $fake 'game_modules')
  Set-Content -LiteralPath (Join-Path $fake 'CMakeCache.txt') -Value 'CMAKE_BUILD_TYPE:STRING=Release', 'FETCHCONTENT_SOURCE_DIR_DOCTEST:PATH='
  $sdkBefore = (Get-Item -LiteralPath (Join-Path $sdk 'sdk.json')).LastWriteTimeUtc
  foreach ($case in @(@{ Out = (Join-Path $scratch 'no-licence/sdk'); Extra = @(); What = 'and nothing is written' },
                      @{ Out = $sdk; Extra = @('-Force'); What = 'and with -Force the SDK already there is left whole' })) {
    $noZip = Join-Path $scratch 'no-licence/sdk.zip'
    $refused = Run (Join-Path $Root 'tools/export-game-sdk.ps1') (@('-Preset', $preset, '-BuildDir', $fake, '-Out', $case.Out, '-Zip', $noZip) + $case.Extra)
    $asBefore = if ($case.Out -eq $sdk) { (Get-Item -LiteralPath (Join-Path $sdk 'sdk.json')).LastWriteTimeUtc -eq $sdkBefore } else { -not (Test-Path -LiteralPath $case.Out) }
    Check ($refused.Code -eq 2 -and ($refused.Output -replace '\s+(\|\s+)?', ' ') -match 'doctest: no licence text in' -and $asBefore -and -not (Test-Path -LiteralPath $noZip)) "an export with a component's licence text missing exits 2 naming the component, $($case.What), nor a zip"
  }

  # The protocol host and its client (T239, G-T63): the SDK's engine-cli starts the SDK's engine-host
  # beside it, outside any checkout, and the host answers with the render methods a tool drives.
  $methods = & (Join-Path $sdk 'bin/engine-cli.exe') engine.methods 2>&1 | Out-String -Width 400
  Check ($LASTEXITCODE -eq 0 -and $methods -match '"render\.capture"' -and $methods -match '"render\.load"') "the SDK's engine-cli runs the SDK's engine-host: engine.methods lists render.load and render.capture"
  # The action map, as a file, and the synthetic walk recorded against it (roadmap P47): the hash is
  # compared as the digits both files hold, never through a JSON number.
  $mapPath = Join-Path $sdk 'content/input-map.json'
  Check (Test-Path -LiteralPath $mapPath -PathType Leaf) 'the SDK has content/input-map.json'
  if (Test-Path -LiteralPath $mapPath) {
    $mapText = Get-Content -LiteralPath $mapPath -Raw
    $mapHash = if ($mapText -match '"hash":\s*(\d+)') { $Matches[1] } else { '' }
    $walkHeader = Get-Content -LiteralPath (Join-Path $sdk 'content/sessions/walk-synthetic.jsonl') -TotalCount 1
    $walkHash = if ($walkHeader -match '"map":(\d+)') { $Matches[1] } else { '' }
    Check ($mapHash -ne '' -and $mapHash -eq $walkHash) "the synthetic walk names the exported map's hash ($walkHash, the map's $mapHash)"
    Check ($mapText -match '"name":\s*"interact"') 'and the exported map has the interact action'
  }
  $sdkJson = Get-Content -LiteralPath (Join-Path $sdk 'sdk.json') -Raw | ConvertFrom-Json -Depth 16
  Check ($sdkJson.format -eq 'engine.game.sdk' -and $sdkJson.commit.Length -ge 7 -and $sdkJson.abi_version -ge 2 -and $sdkJson.preset -eq $preset) 'sdk.json names the commit, the ABI and the preset'
  $relocatable = Get-Content -LiteralPath (Join-Path $sdk 'cmake/build_config.cmake') -Raw
  Check ($relocatable -match 'GM_SDK_ROOT' -and $relocatable -notmatch [regex]::Escape($Root.Replace('\', '/'))) 'the relocatable config names no path into the tree'

  # ---- the headers under a module's own globals ------------------------------------------------
  # A game author's module failed to build against an SDK (batch 70): a parameter named `capacity`
  # in core/containers' dense hash table hid a global of that name in the module, C4459 under the
  # SDK's /W4 /WX. A module's globals are called what a header's parameters are, so this compiles,
  # with the SDK's own compiler, flags and include/, a translation unit that declares the common
  # ones before every container header and instantiates each container with an allocator of its
  # own (member templates called once), and fails on any warning. Compiled, not linked: a module
  # that instantiates a container links engine::assert_fail, which a module does not have.
  $sdkConfig = Get-Content -LiteralPath (Join-Path $sdk 'cmake/build_config.cmake') -Raw
  $sdkGm = @{}
  foreach ($m in [regex]::Matches($sdkConfig, '(?m)^set\((GM_\w+) \[==\[(.*?)\]==\]\)\s*$')) { $sdkGm[$m.Groups[1].Value] = $m.Groups[2].Value }
  if ($sdkConfig -match '(?m)^set\(GM_MSVC TRUE\)' -and (Test-Path -LiteralPath $sdkGm['GM_CXX'] -PathType Leaf)) {
    $namesCpp = Join-Path $scratch 'common_names.cpp'
    Set-Content -LiteralPath $namesCpp -Encoding utf8 -Value @'
#include <cstdlib>

static int capacity = 1;
static int size = 2;
static int count = 3;
static int data = 4;
static int index = 5;

#include <core/containers/fixed_vector.h>
#include <core/containers/flat_map.h>
#include <core/containers/flat_set.h>
#include <core/containers/hash_map.h>
#include <core/containers/hash_set.h>
#include <core/containers/slot_map.h>
#include <core/containers/small_vector.h>
#include <core/containers/vector.h>

namespace {
struct ModuleAlloc {
  static void* allocate(engine::usize bytes, engine::usize align) { return _aligned_malloc(bytes, align); }
  static void deallocate(void* p, engine::usize, engine::usize) noexcept { _aligned_free(p); }
  constexpr bool operator==(const ModuleAlloc&) const noexcept = default;
};
using U32 = engine::u32;
}  // namespace

template class engine::Vector<int, U32, ModuleAlloc>;
template class engine::SmallVector<int, 4, U32, ModuleAlloc>;
template class engine::FixedVector<int, 4>;
template class engine::HashMap<int, int, engine::Hash<int>, std::equal_to<>, U32, ModuleAlloc>;
template class engine::HashSet<int, engine::Hash<int>, std::equal_to<>, U32, ModuleAlloc>;
template class engine::FlatMap<int, int, std::less<>, U32, ModuleAlloc>;
template class engine::FlatSet<int, std::less<>, U32, ModuleAlloc>;
template class engine::SlotMap<int, ModuleAlloc>;

int sdk_common_names_check() {
  const int values[] = {capacity, size, count, data, index};
  engine::Vector<int, U32, ModuleAlloc> v(values, values + 5);
  v.insert(v.begin(), 7);
  v.erase(v.begin(), v.begin() + 1);
  engine::SmallVector<int, 4, U32, ModuleAlloc> s(values, values + 5);
  s.erase(s.begin(), s.begin() + 2);
  engine::FixedVector<int, 4> f;
  f.push_back(values[0]);
  engine::HashMap<int, int, engine::Hash<int>, std::equal_to<>, U32, ModuleAlloc> m;
  m.try_emplace(1, 2);
  engine::HashSet<int, engine::Hash<int>, std::equal_to<>, U32, ModuleAlloc> h;
  h.insert(3);
  engine::FlatMap<int, int, std::less<>, U32, ModuleAlloc> fm;
  fm.try_emplace(4, 5);
  fm.erase(4);
  engine::FlatSet<int, std::less<>, U32, ModuleAlloc> fs;
  fs.insert(6);
  engine::SlotMap<int, ModuleAlloc> sm;
  sm.erase(sm.insert(8));
  return static_cast<int>(v.size() + s.size() + f.size() + m.size() + h.size() + fm.size() + fs.size() + sm.size());
}
'@
    $savedEnv = @{ INCLUDE = $env:INCLUDE; PATH = $env:PATH }
    try {
      if ($sdkGm['GM_ENV_INCLUDE']) { $env:INCLUDE = $sdkGm['GM_ENV_INCLUDE'] }
      if ($sdkGm['GM_ENV_PATH']) { $env:PATH = $sdkGm['GM_ENV_PATH'] + ';' + $env:PATH }
      $ccArgs = @('/nologo', '/c') + @($sdkGm['GM_FLAGS'] -split ';' | Where-Object { $_ }) +
                @($sdkGm['GM_DEFINES'] -split ';' | Where-Object { $_ } | ForEach-Object { "/D$_" }) +
                @("/I$(Join-Path $sdk 'include')", "/Fo$(Join-Path $scratch 'common_names.obj')", $namesCpp)
      $cc = & $sdkGm['GM_CXX'] @ccArgs 2>&1 | ForEach-Object { "$_" }
      $ccCode = $LASTEXITCODE
    }
    finally { $env:INCLUDE = $savedEnv.INCLUDE; $env:PATH = $savedEnv.PATH }
    $said = @($cc | Where-Object { $_ -match 'warning|error' } | ForEach-Object { ($_ -split '[\\/]include[\\/]')[-1] })
    Check ($ccCode -eq 0 -and $said.Count -eq 0) "the container headers compile under a module's globals named capacity, size, count, data and index: $($said -join ' | ')"
  }

  # ---- the template -----------------------------------------------------------------------------
  $bad = Run (Join-Path $Root 'tools/new-game-repo.ps1') @('-Name', '9lives', '-Out', (Join-Path $scratch 'bad'), '-Sdk', $sdk)
  Check ($bad.Code -eq 2 -and $bad.Output -match 'not a C identifier') 'a name that is not a C identifier is refused'
  $new = Run (Join-Path $Root 'tools/new-game-repo.ps1') @('-Name', $name, '-Out', $repo, '-Sdk', $sdk, '-RelativeSdk')
  Check ($new.Code -eq 0) "new-game-repo exits 0: $($new.Output.Substring(0, [Math]::Min(200, $new.Output.Length)))"
  foreach ($rel in @('README.md', 'LICENSE.md', '.gitignore', 'build.ps1', 'run.ps1', 'package.ps1', 'engine-sdk.json', "src/$name.cpp", "src/$name.schema")) {
    Check (Test-Path -LiteralPath (Join-Path $repo $rel) -PathType Leaf) "the repository has $rel"
  }
  $pin = Get-Content -LiteralPath (Join-Path $repo 'engine-sdk.json') -Raw | ConvertFrom-Json -Depth 8
  Check ($pin.commit -eq $sdkJson.commit -and $pin.sdk -eq '../sdk') 'engine-sdk.json pins the SDK and its commit'
  Check ((Select-String -LiteralPath (Join-Path $repo "src/$name.cpp") -Pattern '@@NAME@@' -Quiet) -ne $true) 'no placeholder is left in the module'

  # ---- content from the SDK's own engine-content, in the repository (T233) ----------------------
  # Outside a checkout the content tool finds no derived-data root or pack by itself, as the SDK's
  # engine-view does not, so each command names the repository's (docs/game-authoring.md,
  # "Building content from the SDK"): a container into its ddc/ through the cache, read back by
  # `info`, and one generated material set into its content/materials/generated at 64 texels.
  $content = Join-Path $sdk 'bin/engine-content.exe'
  $meshDir = Join-Path $repo 'meshes'
  New-Item -ItemType Directory -Force -Path $meshDir | Out-Null
  Copy-Item -LiteralPath (Join-Path $Root 'content/test-scenes/tree-bases/ramp.gltf') -Destination $meshDir
  # These run before the module is built and run, because they open no device and so never wait for
  # the GPU lock, and a run that waited past its budget exits 75 before anything after it.
  $t = Get-Date
  $built = & $content build (Join-Path $meshDir 'ramp.gltf') --cache --ddc (Join-Path $repo 'ddc') 2>&1 | Out-String -Width 400
  $builtCode = $LASTEXITCODE
  $container = @(Get-ChildItem -LiteralPath (Join-Path $repo 'ddc/clusters') -Filter '*.clusters' -File -ErrorAction SilentlyContinue)
  Check ($builtCode -eq 0 -and $container.Count -eq 1) "the SDK's engine-content builds a container into the repository's ddc/ ($([int]((Get-Date) - $t).TotalSeconds) s): $($built.Trim().Substring(0, [Math]::Min(200, $built.Trim().Length)))"
  if ($container.Count -eq 1) {
    $info = & $content info $container[0].FullName 2>$null | Out-String -Width 400
    $infoJson = $null
    try { $infoJson = $info | ConvertFrom-Json -Depth 16 } catch { }
    Check ($LASTEXITCODE -eq 0 -and $null -ne $infoJson) "engine-content info reads it back as one JSON line"
  }
  $t = Get-Date
  $packOut = Join-Path $repo 'content/materials/generated'
  $gen = & $content matgen --out $packOut --texels 64 --role gravel/bed 2>&1 | Out-String -Width 400
  Check ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath (Join-Path $packOut 'pack.json')) -and (Test-Path -LiteralPath (Join-Path $packOut 'gravel/bed/base_color.png'))) "engine-content matgen writes a set into the repository's content/materials/generated ($([int]((Get-Date) - $t).TotalSeconds) s): $($gen.Trim().Substring(0, [Math]::Min(200, $gen.Trim().Length)))"
  $nameless = & $content matgen --texels 64 --role gravel/bed 2>&1 | Out-String -Width 400
  Check ($LASTEXITCODE -ne 0 -and $nameless -match 'name --out') "and with no --out it refuses, outside a checkout, naming the flag"
  # The run below is checked for making the repository's ddc/ itself, so this one goes.
  Remove-Item -LiteralPath (Join-Path $repo 'ddc') -Recurse -Force -ErrorAction SilentlyContinue

  # ---- build, run offscreen, read the report ----------------------------------------------------
  $t = Get-Date
  $build = Run (Join-Path $repo 'build.ps1') @()
  Check ($build.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $repo "build/$name.dll"))) "build.ps1 builds the module ($([int]((Get-Date) - $t).TotalSeconds) s): $(($build.Output -split "`n" | Where-Object { $_ -match 'error|built' }) -join ' | ')"
  if ($build.Code -eq 0) {
    $report = Join-Path $scratch 'report.json'
    $t = Get-Date
    $run = Run (Join-Path $repo 'run.ps1') @('-Offscreen', '-Frames', '20', '-Report', $report, '-EngineArgs', '--width 160 --height 96')
    if ($run.Code -eq 75) {
      Write-Host 'tools.game_sdk: engine-view gave up waiting for the GPU lock; not run'
      # A skip says that nothing failed (T423): with a failed check above, the end below reports it.
      if ($failures.Count -eq 0) { exit 75 }
    }
    elseif ($run.Code -eq 3) {
      Write-Host "tools.game_sdk: engine-view unavailable here (no device): $(($run.Output -split "`n" | Where-Object { $_ -match '^engine-view' }) -join ' | ')"
    }
    else {
      Check ($run.Code -eq 0) "run.ps1 -Offscreen exits 0 ($([int]((Get-Date) - $t).TotalSeconds) s): $(($run.Output -split "`n" | Where-Object { $_ -match '^engine-view' }) -join ' | ')"
      Check (Test-Path -LiteralPath $report -PathType Leaf) 'the report was written'
      if (Test-Path -LiteralPath $report) {
        $r = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json -Depth 32
        Check ($null -ne $r.exit -and $r.exit.code -eq 0) "the report's exit is 0 ($($r.exit.reason))"
        Check ($null -ne $r.machine -and $r.machine.adapter.Length -gt 0) "the report names the machine ($($r.machine.adapter))"
        Check ($null -ne $r.frames -and $r.frames.count -eq 20) "the report counts 20 frames ($($r.frames.count))"
        # T373: the replay's frames on the wall clock, one window, for tools/session-power.ps1's watts.
        $w = @($r.measured | Where-Object { $null -ne $_ })
        Check ($w.Count -eq 1 -and $w[0].start_unix_ms -gt 1600000000000 -and $w[0].end_unix_ms -gt $w[0].start_unix_ms) "the report names its frames' window ($($r.version): $($w | ConvertTo-Json -Compress))"
        Check ($null -ne $r.game -and $r.game.ticks -gt 0 -and $r.game.name -eq $name) "the game block names $name, ticked $($r.game.ticks) times"
        Check ($null -ne $r.game.hud -and $r.game.hud.lines.Count -ge 1 -and $r.game.hud.meters.Count -ge 1) "the HUD said a line and a meter: $($r.game.hud.lines -join ' / ')"
        # E at tick 40 reaches the module through the exported map's `interact`; with the first
        # revision's map, which the walk was recorded against until 2026-10-18, it never did.
        Check ($null -ne $r.game.state -and $r.game.state.interactions -eq 1) "the walk's E press reached the module ($($r.game.state.interactions) interactions)"
        Check ($null -ne $r.game.hud_elements -and @($r.game.hud_elements).Count -ge 2) "the report lists the HUD's elements ($(@($r.game.hud_elements).Count))"
      }
      Check (Test-Path -LiteralPath (Join-Path $repo 'ddc') -PathType Container) "the run's cache went to the repository's ddc/"

      # ---- package ------------------------------------------------------------------------------
      $zip = Join-Path $scratch 'package.zip'
      $t = Get-Date
      $pack = Run (Join-Path $sdk 'tools/package-game.ps1') @('-ModuleDll', (Join-Path $repo "build/$name.dll"), '-Scene', (Join-Path $sdk 'content/test-scenes/desert-endless/scene.json'), '-Out', $zip)
      Check ($pack.Code -eq 0 -and (Test-Path -LiteralPath $zip)) "package-game.ps1 from the SDK exits 0 ($([int]((Get-Date) - $t).TotalSeconds) s)"
      if (Test-Path -LiteralPath $zip) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archive = [System.IO.Compression.ZipFile]::OpenRead($zip)
        try { $entries = @($archive.Entries | ForEach-Object { $_.FullName }) } finally { $archive.Dispose() }
        $top = ($entries[0] -split '/')[0]
        Check ($top -match "^$name-$preset-") "the zip's folder is named $name-$preset-<commit> ($top)"
        foreach ($rel in @('package.json', 'run.cmd', 'README.txt', 'engine-view.exe', "game/$name.dll", 'content/test-scenes/desert-endless/scene.json')) {
          Check ($entries -contains "$top/$rel") "the zip holds $rel"
        }
        [System.IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $scratch 'package'))
        $missing = @(Test-ThirdPartyNotices -Folder (Join-Path $scratch "package/$top"))
        Check ($missing.Count -eq 0) "the zip holds the licences the SDK was exported with: $($missing -join ' | ')"
      }
      # A scene outside the SDK is a game repository's own: carried under content/<its directory>.
      $own = Join-Path $repo 'scenes/start'
      New-Item -ItemType Directory -Force -Path $own | Out-Null
      Copy-Item -LiteralPath (Join-Path $sdk 'content/test-scenes/desert-endless/scene.json') -Destination $own
      Copy-Item -LiteralPath (Join-Path $sdk 'content/test-scenes/desert-endless/camera-path.json') -Destination $own
      $zip2 = Join-Path $scratch 'package-own.zip'
      $pack2 = Run (Join-Path $sdk 'tools/package-game.ps1') @('-ModuleDll', (Join-Path $repo "build/$name.dll"), '-Scene', (Join-Path $own 'scene.json'), '-Out', $zip2)
      Check ($pack2.Code -eq 0 -and (Test-Path -LiteralPath $zip2)) "a scene of the repository's own is packaged from the SDK"
      if (Test-Path -LiteralPath $zip2) {
        $archive = [System.IO.Compression.ZipFile]::OpenRead($zip2)
        try { $entries2 = @($archive.Entries | ForEach-Object { $_.FullName }) } finally { $archive.Dispose() }
        $top2 = ($entries2[0] -split '/')[0]
        Check ($entries2 -contains "$top2/content/start/scene.json" -and $entries2 -contains "$top2/content/start/camera-path.json") 'carried under content/<its directory>/ with the file it names'
      }
    }
  }
  Check $true 'no child was lost after the last check above'
}
catch {
  $failures.Add("exception: $($_.Exception.Message) at $($_.ScriptStackTrace)")
}

$seconds = [int]((Get-Date) - $started).TotalSeconds
$sdkBytes = 0
if (Test-Path -LiteralPath $sdk) { $sdkBytes = (Get-ChildItem -LiteralPath $sdk -Recurse -File | Measure-Object Length -Sum).Sum }
if ($failures.Count -gt 0) {
  Write-Host ("tools.game_sdk: {0} of {1} checks failed in {2} s; the scratch directory is kept at {3}" -f $failures.Count, $checks, $seconds, $scratch) -ForegroundColor Red
  foreach ($f in $failures) { Write-Host "  - $f" -ForegroundColor Red }
  exit 1
}
if ($KeepTemp) { Write-Host "kept: $scratch" }
else { Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host ("tools.game_sdk: {0} checks passed in {1} s (the SDK was {2:N1} MB)" -f $checks, $seconds, ($sdkBytes / 1MB))
exit 0
