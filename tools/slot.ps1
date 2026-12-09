#!/usr/bin/env pwsh
<#
.SYNOPSIS
  The warm worktree pool: slot worktrees whose builds stay in place between agents (roadmap T75).

.DESCRIPTION
  tools/slot.ps1 <command> [-Slot N] [options]

  A slot is a worktree at <main checkout>/.claude/worktrees/slot-N with its own build/<preset>
  directories, kept warm. The coordinator resets a slot to main after each merge and assigns one to
  each heavy agent by brief; the agent works in it on a branch of its own and leaves its harness
  worktree alone (docs/ci/what-to-run.md, "The slot pool"). A slot has no branch of its own: it is
  always detached between agents, and the agent makes its branch.

  Commands:
    list      Each slot's path, HEAD, branch or detached, dirty count, the build directories that
              exist with the time of the newest file under each (its last use), its size and file
              count, and the owner marker; then the pool's total. A warm msvc-debug tree is about
              21 GB in 20,000 files, so the sizes are what the pool costs the drive it lives on.
    add       -Slot N [-To <sha|main>]. Makes slot-N: `git worktree add --detach` at the commit
              (default main) in the slots directory. Refuses a slot that exists. The new slot has
              no build/: its first build is whole, from the compiler cache (warm it).
    reset     -Slot N [-To <sha|main>] [-Force]. Detaches the slot at the commit (default main).
              Refuses a dirty tree, a slot with a process whose executable is under it, and a
              claimed slot unless -Force. Leaves build/ in place.
    claim     -Slot N -Owner <row>. Writes build/slot-owner.json (git-ignored with build/): the
              owner, the time, the branch. Refuses a slot already claimed by someone else.
    release   -Slot N. Removes the marker.
    warm      -Slot N [-Preset <names>] [-Base <sha>]. tools/dev.ps1 build in the slot for each
              preset (default msvc-debug,msvc-release), -Affected -Base <sha> when -Base is
              given. Honours CMAKE_BUILD_PARALLEL_LEVEL.

  -SlotsDir overrides where the slot-N directories are looked for (the tests use it); the default
  is <main checkout>/.claude/worktrees, found through the git common directory so the script works
  from any worktree. -Repo names the repository `add` makes a worktree of (the tests use it); the
  default is that main checkout.

  Who runs it: the coordinator claims a slot for a row before the row's agent starts, and resets it
  after the merge; the agent works in the slot and never runs this script (docs/ci/what-to-run.md,
  "The slot pool").

  Exit codes: 0 done, 1 refused or failed (the reason is printed), 2 usage error.
#>
[CmdletBinding()]
param(
  [Parameter(Position = 0)]
  [ValidateSet('list', 'add', 'reset', 'claim', 'release', 'warm')]
  [string]$Command = 'list',
  [int]$Slot = 0,
  [string]$To = 'main',
  [string]$Owner,
  [string[]]$Preset = @('msvc-debug', 'msvc-release'),
  [string]$Base,
  [string]$SlotsDir,
  [string]$Repo,
  [switch]$Force
)

$ErrorActionPreference = 'Stop'
$ScriptRoot = $PSScriptRoot

function Stop-Usage([string]$message) {
  Write-Host "slot: $message" -ForegroundColor Red
  exit 2
}

function Stop-Refused([string]$message) {
  Write-Host "slot: refused: $message" -ForegroundColor Red
  exit 1
}

function Get-MainRoot {
  if ($Repo) { return [System.IO.Path]::GetFullPath($Repo) }
  $common = & git -C $ScriptRoot rev-parse --path-format=absolute --git-common-dir 2>$null
  if (-not $common) { Stop-Usage 'not inside a git checkout' }
  return Split-Path -Parent ([System.IO.Path]::GetFullPath($common))
}

function Get-SlotsDir {
  if ($SlotsDir) { return [System.IO.Path]::GetFullPath($SlotsDir) }
  return Join-Path (Get-MainRoot) '.claude/worktrees'
}

# A size as list prints it: MB under a gigabyte, GB above (10^6 and 10^9 bytes).
function Format-Size([long]$bytes) {
  if ($bytes -lt 1e9) { return ('{0:N0} MB' -f ($bytes / 1e6)) }
  return ('{0:N1} GB' -f ($bytes / 1e9))
}

# One pass over a build tree: its size, its file count and its newest write (the tree's last use).
# DirectoryInfo's enumeration carries each file's length and time, so this costs one directory walk
# and no stat per file: a few seconds for a 20,000-file tree.
function Measure-BuildTree([string]$path) {
  $bytes = [long]0; $files = 0; $newest = [datetime]::MinValue
  foreach ($f in ([System.IO.DirectoryInfo]::new($path)).EnumerateFiles('*', [System.IO.SearchOption]::AllDirectories)) {
    $bytes += $f.Length; $files++
    if ($f.LastWriteTime -gt $newest) { $newest = $f.LastWriteTime }
  }
  [pscustomobject]@{ Bytes = $bytes; Files = $files; Newest = if ($files -gt 0) { $newest } else { $null } }
}

function Get-SlotPath([int]$n) {
  if ($n -lt 1) { Stop-Usage '-Slot N is required (1 or more)' }
  $path = Join-Path (Get-SlotsDir) "slot-$n"
  if (-not (Test-Path -LiteralPath (Join-Path $path '.git'))) { Stop-Refused "slot-$n is not a worktree at $path" }
  return $path
}

function Invoke-Git([string]$path, [string[]]$gitArgs) {
  $out = & git -C $path @gitArgs 2>&1
  return [pscustomobject]@{ Code = $LASTEXITCODE; Out = @($out | ForEach-Object { "$_" }) }
}

function Get-MarkerPath([string]$path) { Join-Path $path 'build/slot-owner.json' }

function Read-Marker([string]$path) {
  $m = Get-MarkerPath $path
  if (-not (Test-Path -LiteralPath $m)) { return $null }
  try { return Get-Content -Raw -LiteralPath $m | ConvertFrom-Json } catch { return [pscustomobject]@{ owner = '(unreadable marker)'; time = ''; branch = '' } }
}

# **Work in a slot, as the machine's process table shows it** (T323; docs/ci/what-to-run.md, "The slot
# pool"). Until batch 89 this asked only for a process whose executable lives under the slot, and said
# that found compilers: it found test runs and engine binaries, but MSVC's `cl`, `link`, `ninja`,
# `cmake` and `ccache` live outside every slot, so a reset or a release beside a running build saw
# nothing of it. Now a process is the slot's when (1) its executable is under the slot, (2) its command
# line names the slot's folder (dev.ps1's pwsh, a lock tool's run with `-Cwd`, `cmake --build <slot>/build/...`,
# `cl` and `ccache` with a source under the slot, `git -C <slot>`), or (3) a process found so started it,
# at any depth (ninja under cmake under dev.ps1; a child that started before its parent is a reused id,
# not a child). The process asking, and every process that started it, are never counted: the shell that
# runs `slot.ps1 reset` may name the slot itself. **What it cannot see**: another process's working
# directory, which Windows keeps in that process's own memory and no table gives, so a build started by
# hand inside the slot whose command line names nothing under it, by a shell that names nothing under it
# either (`ninja` typed at a prompt that `cd`'d there), is not found; nor is a process whose command line
# the caller may not read (another user's). Returns { Id; Name; Why } a process.
function Select-ProcessesUnder {
  param([string]$Path, [object[]]$Table, [int[]]$Exclude = @())
  # Either slash, either case: the slot's path and every string it is looked for in are read with `/`
  # for each separator (`cmake --build D:/.../slot-2/build`, `-Cwd D:\...\slot-2`), case ignored.
  $norm = { param([string]$s) $s.Replace('\', '/') }
  $full = (& $norm ([System.IO.Path]::GetFullPath($Path))).TrimEnd('/')
  $prefix = $full + '/'
  $names = { param([string]$s) if (-not $s) { return $false }; $s = & $norm $s
             if ($s.IndexOf($prefix, [StringComparison]::OrdinalIgnoreCase) -ge 0) { return $true }
             # The folder itself at the end of an argument (`-Cwd <slot>`, `git -C <slot>`, `Set-Location <slot>;`),
             # quoted or not; `slot-1` is never found in `slot-10`.
             return [regex]::IsMatch($s, '(?i)' + [regex]::Escape($full) + '/?(?=["''\s;,)]|$)') }
  $byId = @{}; foreach ($p in $Table) { $byId[[int]$p.Id] = $p }
  $why = @{}
  foreach ($p in $Table) {
    if ([int]$p.Id -in $Exclude) { continue }
    $exe = & $norm "$($p.Path)"
    if ($exe -and $exe.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { $why[[int]$p.Id] = 'its executable is under the slot' }
    elseif (& $names "$($p.CommandLine)") { $why[[int]$p.Id] = 'its command line names the slot' }
  }
  # Descendants of what was found, to any depth; a parent id is trusted only when the parent started first.
  $grew = $true
  while ($grew) {
    $grew = $false
    foreach ($p in $Table) {
      $id = [int]$p.Id
      if ($why.ContainsKey($id) -or $id -in $Exclude -or -not $byId.ContainsKey([int]$p.Parent) -or -not $why.ContainsKey([int]$p.Parent) -or [int]$p.Parent -eq $id) { continue }
      $par = $byId[[int]$p.Parent]
      if ($p.Started -and $par.Started -and [datetime]$p.Started -lt [datetime]$par.Started) { continue }
      $why[$id] = "started by $($par.Name) ($($par.Id))"; $grew = $true
    }
  }
  @($Table | Where-Object { $why.ContainsKey([int]$_.Id) } | Sort-Object { [int]$_.Id } | ForEach-Object { [pscustomobject]@{ Id = [int]$_.Id; Name = "$($_.Name)"; Why = $why[[int]$_.Id] } })
}

# The machine's process table, one read: on Windows Win32_Process (id, parent, executable, command line,
# start), elsewhere Get-Process. Each field is read once into a plain object: a process that exits
# between two reads of a script property answers null the second time, and a call on null stopped this
# script once in a full run (docs/ci/what-to-run.md, "Checks on events, not seconds").
function Get-ProcessTable {
  if ($IsWindows) {
    return @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | ForEach-Object {
        [pscustomobject]@{ Id = [int]$_.ProcessId; Parent = [int]$_.ParentProcessId; Name = "$($_.Name)"; Path = "$($_.ExecutablePath)"; CommandLine = "$($_.CommandLine)"; Started = $_.CreationDate } })
  }
  return @(Get-Process -ErrorAction SilentlyContinue | ForEach-Object {
      $pp = try { $_.Parent } catch { $null }
      $st = try { $_.StartTime } catch { $null }
      [pscustomobject]@{ Id = [int]$_.Id; Parent = $(if ($pp) { [int]$pp.Id } else { 0 }); Name = "$($_.ProcessName)"; Path = "$($_.Path)"; CommandLine = "$($_.CommandLine)"; Started = $st } })
}

# The process asking and every process that started it, on a table: a parent id is followed only to a
# parent that started no later than its child, since a parent that exited leaves its id to be reused by
# any later process (a build's among them), which is not the asker's and must not be left out.
function Select-AskerChain {
  param([object[]]$Table, [int]$Self)
  $byId = @{}; foreach ($p in $Table) { $byId[[int]$p.Id] = $p }
  $chain = [Collections.Generic.List[int]]::new(); $chain.Add($Self); $at = $Self
  while ($byId.ContainsKey($at)) {
    $child = $byId[$at]; $up = [int]$child.Parent
    if (-not $up -or $chain.Contains($up) -or -not $byId.ContainsKey($up)) { break }
    $par = $byId[$up]
    if ($child.Started -and $par.Started -and [datetime]$par.Started -gt [datetime]$child.Started) { break }
    $chain.Add($up); $at = $up
  }
  return $chain.ToArray()
}

function Get-ProcessesUnder([string]$path) {
  $table = Get-ProcessTable
  Select-ProcessesUnder -Path $path -Table $table -Exclude (Select-AskerChain -Table $table -Self $PID)
}

function Get-SlotDirs {
  $dir = Get-SlotsDir
  if (-not (Test-Path -LiteralPath $dir)) { return @() }
  @(Get-ChildItem -LiteralPath $dir -Directory -Filter 'slot-*' |
      Where-Object { $_.Name -match '^slot-(\d+)$' -and (Test-Path -LiteralPath (Join-Path $_.FullName '.git')) } |
      Sort-Object { [int]($_.Name -replace '^slot-', '') })
}

function Invoke-List {
  $slots = Get-SlotDirs
  if ($slots.Count -eq 0) { Write-Host "slot: no slot worktrees under $(Get-SlotsDir)"; return }
  $poolBytes = [long]0; $poolFiles = 0
  foreach ($s in $slots) {
    $head = (Invoke-Git $s.FullName @('rev-parse', '--short=8', 'HEAD')).Out | Select-Object -First 1
    $branch = (Invoke-Git $s.FullName @('symbolic-ref', '--short', '-q', 'HEAD')).Out | Select-Object -First 1
    $dirty = @((Invoke-Git $s.FullName @('status', '--porcelain')).Out | Where-Object { $_ }).Count
    $state = if ($branch) { "branch $branch" } else { 'detached' }
    Write-Host "$($s.Name)  $($s.FullName)"
    Write-Host "  head $head ($state), dirty $dirty"
    $buildRoot = Join-Path $s.FullName 'build'
    $builds = @()
    if (Test-Path -LiteralPath $buildRoot) {
      foreach ($b in Get-ChildItem -LiteralPath $buildRoot -Directory) {
        $t = Measure-BuildTree $b.FullName
        $poolBytes += $t.Bytes; $poolFiles += $t.Files
        $when = if ($t.Newest) { $t.Newest.ToString('yyyy-MM-dd HH:mm') } else { 'empty' }
        $builds += "$($b.Name) (last $when, $(Format-Size $t.Bytes), $($t.Files) files)"
      }
    }
    Write-Host "  builds: $(if ($builds.Count) { $builds -join ', ' } else { 'none' })"
    $m = Read-Marker $s.FullName
    if ($m) { Write-Host "  owner: $($m.owner) since $($m.time) on $($m.branch)" } else { Write-Host '  owner: free' }
  }
  Write-Host "pool: $($slots.Count) slots, build trees $(Format-Size $poolBytes) in $poolFiles files"
}

function Invoke-Add {
  if ($Slot -lt 1) { Stop-Usage '-Slot N is required (1 or more)' }
  $dir = Get-SlotsDir
  $path = Join-Path $dir "slot-$Slot"
  if (Test-Path -LiteralPath $path) { Stop-Refused "slot-$Slot already exists at $path" }
  $main = Get-MainRoot
  $rev = Invoke-Git $main @('rev-parse', '--verify', '--quiet', "$To^{commit}")
  if ($rev.Code -ne 0 -or -not $rev.Out[0]) { Stop-Refused "'$To' is not a commit" }
  $sha = $rev.Out[0]
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  $add = Invoke-Git $main @('worktree', 'add', '--detach', $path, $sha)
  if ($add.Code -ne 0) { Stop-Refused "git worktree add failed: $($add.Out -join ' ')" }
  Write-Host "slot-$Slot added at $path, detached at $($sha.Substring(0, 8)) ($To); no build yet: its first is whole, from the compiler cache (slot.ps1 warm -Slot $Slot)"
}

function Invoke-Reset {
  $path = Get-SlotPath $Slot
  $m = Read-Marker $path
  if ($m -and -not $Force) { Stop-Refused "slot-$Slot is claimed by $($m.owner) since $($m.time); release it first, or -Force" }
  $dirty = @((Invoke-Git $path @('status', '--porcelain')).Out | Where-Object { $_ })
  if ($dirty.Count -gt 0) { Stop-Refused "slot-$Slot has $($dirty.Count) uncommitted change(s), first: $($dirty[0])" }
  $busy = Get-ProcessesUnder $path
  if ($busy.Count -gt 0) {
    $names = ($busy | Select-Object -First 5 | ForEach-Object { "$($_.Name) ($($_.Id): $($_.Why))" }) -join ', '
    Stop-Refused "slot-$Slot has $($busy.Count) running process(es) from under it: $names"
  }
  $rev = Invoke-Git $path @('rev-parse', '--verify', '--quiet', "$To^{commit}")
  if ($rev.Code -ne 0 -or -not $rev.Out[0]) { Stop-Refused "'$To' is not a commit" }
  $sha = $rev.Out[0]
  $co = Invoke-Git $path @('checkout', '--detach', $sha)
  if ($co.Code -ne 0) { Stop-Refused "git checkout --detach failed: $($co.Out -join ' ')" }
  if ($m) { Remove-Item -LiteralPath (Get-MarkerPath $path) -Force }
  Write-Host "slot-$Slot reset: detached at $($sha.Substring(0, 8)) ($To); build/ left in place"
}

function Invoke-Claim {
  if (-not $Owner) { Stop-Usage 'claim needs -Owner <row>' }
  $path = Get-SlotPath $Slot
  $m = Read-Marker $path
  if ($m -and $m.owner -ne $Owner) { Stop-Refused "slot-$Slot is already claimed by $($m.owner) since $($m.time)" }
  $branch = (Invoke-Git $path @('symbolic-ref', '--short', '-q', 'HEAD')).Out | Select-Object -First 1
  $dir = Join-Path $path 'build'
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  $marker = [ordered]@{ owner = $Owner; time = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss'); branch = if ($branch) { "$branch" } else { '(detached)' } }
  [System.IO.File]::WriteAllText((Get-MarkerPath $path), ($marker | ConvertTo-Json), (New-Object System.Text.UTF8Encoding $false))
  Write-Host "slot-$Slot claimed by $Owner"
}

function Invoke-Release {
  $path = Get-SlotPath $Slot
  $m = Read-Marker $path
  if (-not $m) { Write-Host "slot-$Slot was not claimed"; return }
  Remove-Item -LiteralPath (Get-MarkerPath $path) -Force
  Write-Host "slot-$Slot released (was $($m.owner))"
}

function Invoke-Warm {
  $path = Get-SlotPath $Slot
  $dev = Join-Path $path 'tools/dev.ps1'
  if (-not (Test-Path -LiteralPath $dev)) { Stop-Refused "slot-$Slot has no tools/dev.ps1" }
  $names = @($Preset | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
  foreach ($p in $names) {
    $a = @('-NoProfile', '-File', $dev, 'build', '-Preset', $p)
    if ($Base) { $a += @('-Affected', '-Base', $Base) }
    Write-Host "slot-$Slot warm: dev.ps1 build -Preset $p$(if ($Base) { " -Affected -Base $Base" }) (CMAKE_BUILD_PARALLEL_LEVEL=$(if ($env:CMAKE_BUILD_PARALLEL_LEVEL) { $env:CMAKE_BUILD_PARALLEL_LEVEL } else { 'unset' }))"
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    Push-Location $path
    try { & pwsh @a; $code = $LASTEXITCODE } finally { Pop-Location }
    if ($code -ne 0) { Stop-Refused "build of $p failed with exit $code after $([int]$sw.Elapsed.TotalSeconds) s" }
    Write-Host "slot-$Slot warm: $p built in $([int]$sw.Elapsed.TotalSeconds) s"
  }
}

switch ($Command) {
  'list'    { Invoke-List }
  'add'     { Invoke-Add }
  'reset'   { Invoke-Reset }
  'claim'   { Invoke-Claim }
  'release' { Invoke-Release }
  'warm'    { Invoke-Warm }
}
exit 0
