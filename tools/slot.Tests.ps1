#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/slot.ps1. Runs under CTest as `tools.slot`.

.DESCRIPTION
  Builds a small repository and two slot worktrees in a fresh GUID directory under the system temp
  directory (two copies of this script never share one), then drives every subcommand through
  `pwsh -File tools/slot.ps1 ... -SlotsDir <fixture>` and asserts the exit code *and* the message:
  list shows the head, branch or detached state, dirty count, build directories with their size
  and file count, the owner and the pool's total; add makes a detached worktree at the commit and
  refuses a slot that exists and an unknown commit; reset
  detaches at the commit and keeps build/, and refuses a dirty tree, a claimed slot (unless
  -Force), a running process from under the slot, and an unknown commit; claim refuses a second
  owner; release frees the slot; warm runs the slot's own tools/dev.ps1 with -Affected -Base.

      pwsh tools/slot.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'
$slotScript = Join-Path $PSScriptRoot 'slot.ps1'
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$base = Join-Path ([IO.Path]::GetTempPath()) "engine-slot-$([guid]::NewGuid().ToString('N'))"

function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$Seen = $null) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false; Write-Host "       ($($_.Exception.Message))" }
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    # -Seen: what a check on a table looked at (docs/ci/tool-output.md).
    if ($Seen) { try { @(& $Seen) | ForEach-Object { Write-Host "       saw: $_" } } catch { Write-Host "       (what it saw does not print: $($_.Exception.Message))" } }
    # A check that fails once in many runs has to name itself: what the last call of slot.ps1
    # returned. (2026-12-04: "claim without -Owner is a usage error (2)" failed once in the minimal
    # Linux container and passed in the debug one on the same tree; its path can only exit 2, so the
    # child pwsh itself is the suspect, and the log held neither its code nor its output.)
    if ($script:last_call) {
      $text = "$($script:last_call.Out)".Trim()
      if ($text.Length -gt 600) { $text = $text.Substring(0, 600) + ' ...' }
      Write-Host "       last slot.ps1 call: exit $($script:last_call.Code): $text"
    }
  }
}

function Invoke-Slot([string[]]$slotArgs) {
  $out = (& pwsh -NoProfile -File $slotScript @slotArgs -SlotsDir $slots *>&1 | Out-String)
  $script:last_call = [pscustomobject]@{ Code = $LASTEXITCODE; Out = $out }
  $script:last_call
}

function Invoke-TGit([string]$dir, [string[]]$gitArgs) {
  $o = & git -C $dir -c user.name=t -c user.email=t@example.com -c commit.gpgsign=false @gitArgs 2>&1
  if ($LASTEXITCODE -ne 0) { throw "Invoke-TGit $gitArgs failed: $o" }
  return ($o | Out-String).Trim()
}

try {
  Write-Host 'slot tests'
  $repo = Join-Path $base 'repo'
  $slots = Join-Path $base 'slots'
  New-Item -ItemType Directory -Force -Path $repo, $slots | Out-Null
  Invoke-TGit $repo @('init', '-q', '-b', 'main') | Out-Null
  Set-Content -LiteralPath (Join-Path $repo 'a.txt') 'one'
  Invoke-TGit $repo @('add', '.') | Out-Null
  Invoke-TGit $repo @('commit', '-q', '-m', 'one') | Out-Null
  $first = Invoke-TGit $repo @('rev-parse', 'HEAD')
  Set-Content -LiteralPath (Join-Path $repo 'a.txt') 'two'
  Invoke-TGit $repo @('commit', '-q', '-am', 'two') | Out-Null
  $second = Invoke-TGit $repo @('rev-parse', 'HEAD')
  foreach ($n in 1, 2) { Invoke-TGit $repo @('worktree', 'add', '-q', '--detach', (Join-Path $slots "slot-$n"), $first) | Out-Null }
  $s1 = Join-Path $slots 'slot-1'
  $s2 = Join-Path $slots 'slot-2'
  # A fake warm build in slot-1; the fixture repo has no .gitignore, so ignore build/ the way the real one does.
  New-Item -ItemType Directory -Force -Path (Join-Path $s1 'build/msvc-debug') | Out-Null
  Set-Content -LiteralPath (Join-Path $s1 'build/msvc-debug/obj.o') 'x'
  Set-Content -LiteralPath (Join-Path $repo '.git/info/exclude') '/build/'
  # Two megabytes beside the object, so the tree's size is a number list has to add up.
  [IO.File]::WriteAllBytes((Join-Path $s1 'build/msvc-debug/big.bin'), (New-Object byte[] 2000000))
  $treeBytes = (Get-ChildItem -LiteralPath (Join-Path $s1 'build/msvc-debug') -File | Measure-Object Length -Sum).Sum

  $r = Invoke-Slot @('list')
  Test-That 'list exits 0 and names both slots' { $r.Code -eq 0 -and $r.Out.Contains('slot-1') -and $r.Out.Contains('slot-2') }
  Test-That 'list shows a detached head by its short sha' { $r.Out.Contains("head $($first.Substring(0, 8)) (detached)") }
  Test-That 'list shows the build directory and its time' { $r.Out -match 'builds: msvc-debug \(last \d{4}-\d\d-\d\d' }
  Test-That 'list says none for a slot with no build, and free for no owner' { $r.Out.Contains('builds: none') -and $r.Out.Contains('owner: free') }
  Test-That "list shows a build tree's size and file count" { $r.Out -match 'builds: msvc-debug \(last [^,]+, 2 MB, 2 files\)' }
  Test-That "list ends with the pool's total" { $r.Out.Contains("pool: 2 slots, build trees $('{0:N0} MB' -f ($treeBytes / 1e6)) in 2 files") }

  # add makes a slot: a detached worktree of the repository at the commit, no build yet.
  $r = (& pwsh -NoProfile -File $slotScript add -Slot 3 -To $first -SlotsDir $slots -Repo $repo *>&1 | Out-String)
  $code = $LASTEXITCODE
  $s3 = Join-Path $slots 'slot-3'
  Test-That 'add makes slot-3 detached at the commit' {
    $code -eq 0 -and $r.Contains('slot-3 added') -and (Test-Path (Join-Path $s3 '.git')) -and (Invoke-TGit $s3 @('rev-parse', 'HEAD')) -eq $first -and
      (Invoke-TGit $s3 @('rev-parse', '--abbrev-ref', 'HEAD')) -eq 'HEAD'
  }
  $r = Invoke-Slot @('list')
  Test-That 'list takes the new slot, with no build' { $r.Out -match '(?s)slot-3 .*head [0-9a-f]{8} \(detached\).*builds: none' -and $r.Out.Contains('pool: 3 slots') }
  $r = (& pwsh -NoProfile -File $slotScript add -Slot 1 -SlotsDir $slots -Repo $repo *>&1 | Out-String)
  Test-That 'add refuses a slot that exists' { $LASTEXITCODE -eq 1 -and $r.Contains('slot-1 already exists') }
  $r = (& pwsh -NoProfile -File $slotScript add -Slot 4 -To no-such-ref -SlotsDir $slots -Repo $repo *>&1 | Out-String)
  Test-That 'add refuses an unknown commit and makes nothing' { $LASTEXITCODE -eq 1 -and $r.Contains('is not a commit') -and -not (Test-Path (Join-Path $slots 'slot-4')) }
  $r = Invoke-Slot @('add')
  Test-That 'add without -Slot is a usage error (2)' { $r.Code -eq 2 }

  $r = Invoke-Slot @('claim', '-Slot', '1', '-Owner', 'W91')
  Test-That 'claim writes the marker and exits 0' { $r.Code -eq 0 -and (Test-Path (Join-Path $s1 'build/slot-owner.json')) }
  Test-That 'the marker is not a change git sees' { (Invoke-TGit $s1 @('status', '--porcelain')) -eq '' }
  $r = Invoke-Slot @('claim', '-Slot', '1', '-Owner', 'S100')
  Test-That 'a second owner is refused' { $r.Code -eq 1 -and $r.Out.Contains('already claimed by W91') }
  $r = Invoke-Slot @('claim', '-Slot', '1', '-Owner', 'W91')
  Test-That 'the same owner may claim again' { $r.Code -eq 0 }
  $r = Invoke-Slot @('list')
  Test-That 'list shows the owner' { $r.Out.Contains('owner: W91 since') }

  $r = Invoke-Slot @('reset', '-Slot', '1', '-To', $second)
  Test-That 'reset refuses a claimed slot' { $r.Code -eq 1 -and $r.Out.Contains('claimed by W91') -and (Invoke-TGit $s1 @('rev-parse', 'HEAD')) -eq $first }
  $r = Invoke-Slot @('reset', '-Slot', '1', '-To', $second, '-Force')
  Test-That '-Force crosses the claim, detaches at the commit and clears the marker' {
    $r.Code -eq 0 -and (Invoke-TGit $s1 @('rev-parse', 'HEAD')) -eq $second -and -not (Test-Path (Join-Path $s1 'build/slot-owner.json'))
  }
  Test-That 'reset leaves build/ in place' { Test-Path (Join-Path $s1 'build/msvc-debug/obj.o') }

  $r = Invoke-Slot @('reset', '-Slot', '1', '-To', 'main')
  Test-That "reset -To main resolves main in the slot's repository" { $r.Code -eq 0 -and (Invoke-TGit $s1 @('rev-parse', 'HEAD')) -eq $second }
  $r = Invoke-Slot @('reset', '-Slot', '1', '-To', 'no-such-ref')
  Test-That 'an unknown commit is refused' { $r.Code -eq 1 -and $r.Out.Contains('is not a commit') }

  Set-Content -LiteralPath (Join-Path $s2 'a.txt') 'edited'
  $r = Invoke-Slot @('reset', '-Slot', '2', '-To', $second)
  Test-That 'reset refuses a dirty tree and leaves it alone' { $r.Code -eq 1 -and $r.Out.Contains('uncommitted') -and (Invoke-TGit $s2 @('rev-parse', 'HEAD')) -eq $first }
  $r = Invoke-Slot @('list')
  Test-That 'list counts the dirty file' { $r.Out.Contains('dirty 1') }
  Invoke-TGit $s2 @('checkout', '--', 'a.txt') | Out-Null

  # T323: a build in a slot is found on a table of processes as the machine gives one: by its
  # executable, by a command line that names the slot (its folder at an argument's end included), and
  # by being started by one of those at any depth; a reused parent id, a sibling slot's name, and the
  # process asking with what started it are not the slot's. The function is the script's own.
  $slotAst = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'slot.ps1'), [ref]$null, [ref]$null)
  Invoke-Expression ($slotAst.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Select-ProcessesUnder' }, $true) | Select-Object -First 1).Extent.Text
  $sep = [IO.Path]::DirectorySeparatorChar; $t0 = [datetime]'2026-12-08T20:00:00'
  $row = { param([int]$id, [int]$parent, [string]$name, [string]$path, [string]$cmd, [int]$at) [pscustomobject]@{ Id = $id; Parent = $parent; Name = $name; Path = $path; CommandLine = $cmd; Started = $t0.AddSeconds($at) } }
  $table = @(
    (& $row 1 900 'pwsh' 'C:\pwsh\pwsh.exe' "pwsh -NoProfile -File $s2$($sep)tools$($sep)dev.ps1 build -Preset msvc-debug" 0),
    (& $row 2 1 'cmake' 'C:\cmake\bin\cmake.exe' 'cmake --build build/msvc-debug' 1),
    (& $row 3 2 'ninja' 'C:\cmake\bin\ninja.exe' 'ninja' 2),
    (& $row 4 3 'cl' 'C:\VS\cl.exe' 'cl /c x.cpp' -5),
    (& $row 5 901 'ccache' 'C:\ccache\ccache.exe' "ccache cl.exe /c $s2$($sep)core$($sep)base$($sep)x.cpp" 3),
    (& $row 6 902 'pwsh' 'C:\pwsh\pwsh.exe' "pwsh -File row-lock.ps1 run -Kind build -Cwd $s2" 4),
    (& $row 7 903 'pwsh' 'C:\pwsh\pwsh.exe' "pwsh -File row-lock.ps1 run -Kind build -Cwd ${s2}0" 4),
    (& $row 8 904 'pwsh' 'C:\pwsh\pwsh.exe' "pwsh -Command git -C '$s2' status" 5),
    (& $row 9 8 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh -File slot.ps1 reset -Slot 2' 6),
    (& $row 10 905 'engine_view_tests' "$s2$($sep)build$($sep)msvc-debug$($sep)bin$($sep)t.exe" 't.exe' 7),
    (& $row 11 906 'explorer' 'C:\Windows\explorer.exe' 'explorer.exe' 0),
    # The other slash and the other case; the folder before a `;`; a sibling slot before one.
    (& $row 12 907 'cmake' 'C:\cmake\bin\cmake.exe' ('cmake --build ' + $s2.Replace('\', '/').ToUpperInvariant() + '/build/msvc-debug') 8),
    (& $row 13 908 'pwsh' 'C:\pwsh\pwsh.exe' "pwsh -Command Set-Location $s2; ninja" 9),
    (& $row 14 909 'pwsh' 'C:\pwsh\pwsh.exe' "pwsh -Command Set-Location ${s2}0; ninja" 9))
  $found = @(Select-ProcessesUnder -Path $s2 -Table $table -Exclude @(9, 8))
  $foundText = @($found | ForEach-Object { '{0}:{1}' -f $_.Id, $_.Why }) -join '|'
  Test-That 'a build is found by its executable, a command line naming the slot (either slash, either case), and what those started; not a reused id, a sibling slot or the asker (T323)' {
    $foundText -eq '1:its command line names the slot|2:started by pwsh (1)|3:started by cmake (2)|5:its command line names the slot|6:its command line names the slot|10:its executable is under the slot|12:its command line names the slot|13:its command line names the slot'
  } { $foundText }
  # The asker's chain on a table: followed up while each parent started no later than its child; a
  # parent id reused by a later process (here a build of the slot's) ends it, and so does a cycle.
  Invoke-Expression ($slotAst.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Select-AskerChain' }, $true) | Select-Object -First 1).Extent.Text
  $asked = @(
    (& $row 30 20 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh' 0), (& $row 40 30 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh' 5), (& $row 50 40 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh -File slot.ps1 reset -Slot 2' 10),
    (& $row 41 900 'cmake' 'C:\cmake\bin\cmake.exe' "cmake --build $s2$($sep)build$($sep)msvc-debug" 20), (& $row 60 41 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh -File slot.ps1 reset -Slot 2' 10),
    (& $row 70 71 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh' 0), (& $row 71 70 'pwsh' 'C:\pwsh\pwsh.exe' 'pwsh' 0))
  $c50 = (Select-AskerChain -Table $asked -Self 50) -join ','; $c60 = (Select-AskerChain -Table $asked -Self 60) -join ','; $c70 = (Select-AskerChain -Table $asked -Self 70) -join ','
  $reused = (@(Select-ProcessesUnder -Path $s2 -Table $asked -Exclude (Select-AskerChain -Table $asked -Self 60)) | ForEach-Object { $_.Id }) -join ','
  Test-That 'the asker and what started it are left out, and nothing else: a reused parent id is not the asker''s, a cycle ends (T323)' {
    $c50 -eq '50,40,30' -and $c60 -eq '60' -and $c70 -eq '70,71' -and $reused -eq '41'
  } { "chain of 50: $c50; of 60: $c60; of 70: $c70; found beside 60: $reused" }

  # A process whose executable is under the slot: a copy of pwsh sleeping.
  $pwshExe = (Get-Process -Id $PID).Path
  $copy = Join-Path $s2 ('hold' + [IO.Path]::GetExtension($pwshExe))
  $proc = $null
  try {
    $shell = Split-Path -Parent $pwshExe
    $dest = Join-Path $s2 'build/pwsh'
    New-Item -ItemType Directory -Force -Path $dest | Out-Null
    # The files, not the links: the Linux install carries symbolic links for its remoting client
    # (libcrypto.so.1.0.0 and its kind) that point outside the directory and dangle in a container,
    # and a wildcard Copy-Item stops at the first of them (gate b57, 2026-11-09, all three
    # containers); the copy of pwsh that sleeps here needs none of them.
    Get-ChildItem -LiteralPath $shell -Recurse -Force -File | Where-Object { -not $_.LinkType } | ForEach-Object {
      $rel = $_.FullName.Substring($shell.Length).TrimStart('\', '/')
      $to = Join-Path $dest $rel
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
      Copy-Item -LiteralPath $_.FullName -Destination $to -Force
    }
    $held = Join-Path $s2 ('build/pwsh/' + (Split-Path -Leaf $pwshExe))
    # Both checks wait on events, not seconds (docs/ci/what-to-run.md, "Checks on events, not
    # seconds"): the refusal waits until slot.ps1's own question, a process whose executable is
    # under the slot, finds the sleeper (it was an 800 ms sleep), and the reset waits until the
    # same question finds nothing (it was a kill and a wait of at most 5 s, which a loaded machine
    # outlasted once in a full run, so the reset saw the process still dying and refused). The
    # deadlines only end a case that would otherwise hang; they are never what it measures.
    # Path read once, as slot.ps1 reads it: a second read of a process that has just exited is null.
    $prefix = $s2.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $under = { @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $exe = $_.Path; $exe -and $exe.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) }).Count }
    $proc = Start-Process -FilePath $held -ArgumentList '-NoProfile', '-Command', 'Start-Sleep 300' -PassThru
    $until = [DateTime]::UtcNow.AddSeconds(120)
    while ((& $under) -eq 0 -and -not $proc.HasExited -and [DateTime]::UtcNow -lt $until) { Start-Sleep -Milliseconds 50 }
    # Not `$seen`: a condition runs inside Test-That, whose -Seen parameter that name would read (names
    # are case-blind), so the case failed with every one of its conditions true (T327, 2026-12-09).
    $sleeperFound = (& $under) -gt 0
    $r = Invoke-Slot @('reset', '-Slot', '2', '-To', $second)
    Test-That 'reset refuses while a process runs from under the slot' { $sleeperFound -and $r.Code -eq 1 -and $r.Out.Contains('running process') -and (Invoke-TGit $s2 @('rev-parse', 'HEAD')) -eq $first }
  } finally {
    # The test started this one itself, so the test ends it, and waits until it is gone.
    if ($proc -and -not $proc.HasExited) { $proc.Kill() }
    if ($proc) { $proc.WaitForExit(120000) | Out-Null }
  }
  $until = [DateTime]::UtcNow.AddSeconds(120)
  while ((& $under) -gt 0 -and [DateTime]::UtcNow -lt $until) { Start-Sleep -Milliseconds 50 }
  $gone = (& $under) -eq 0
  $r = Invoke-Slot @('reset', '-Slot', '2', '-To', $second)
  Test-That 'and resets once it has ended' { $gone -and $r.Code -eq 0 -and (Invoke-TGit $s2 @('rev-parse', 'HEAD')) -eq $second }

  $r = Invoke-Slot @('release', '-Slot', '1')
  Test-That 'release of a free slot says so and exits 0' { $r.Code -eq 0 -and $r.Out.Contains('was not claimed') }
  Invoke-Slot @('claim', '-Slot', '1', '-Owner', 'G136') | Out-Null
  $r = Invoke-Slot @('release', '-Slot', '1')
  Test-That 'release removes the marker' { $r.Code -eq 0 -and $r.Out.Contains('was G136') -and -not (Test-Path (Join-Path $s1 'build/slot-owner.json')) }

  $r = Invoke-Slot @('claim', '-Slot', '1')
  Test-That 'claim without -Owner is a usage error (2)' { $r.Code -eq 2 }
  $r = Invoke-Slot @('reset')
  Test-That 'reset without -Slot is a usage error (2)' { $r.Code -eq 2 }
  $r = Invoke-Slot @('reset', '-Slot', '9')
  Test-That 'a slot that does not exist is refused' { $r.Code -eq 1 -and $r.Out.Contains('slot-9 is not a worktree') }

  # warm runs the slot's own tools/dev.ps1: a stub that records its arguments.
  New-Item -ItemType Directory -Force -Path (Join-Path $s1 'tools') | Out-Null
  Set-Content -LiteralPath (Join-Path $s1 'tools/dev.ps1') 'param([string]$Command,[string]$Preset,[switch]$Affected,[string]$Base); "stub $Command $Preset $Affected $Base" | Add-Content (Join-Path $PSScriptRoot "../warm.log")'
  $r = Invoke-Slot @('warm', '-Slot', '1', '-Preset', 'msvc-debug,msvc-release', '-Base', 'abc1234')
  $log = Get-Content -LiteralPath (Join-Path $s1 'warm.log') -ErrorAction SilentlyContinue
  Test-That 'warm builds each preset in the slot with -Affected -Base' {
    $r.Code -eq 0 -and $log.Count -eq 2 -and $log[0] -eq 'stub build msvc-debug True abc1234' -and $log[1] -eq 'stub build msvc-release True abc1234'
  }
} finally {
  if ($KeepTemp) {
    Write-Host "kept $base"
  } else {
    Remove-Item -Recurse -Force -LiteralPath $base -ErrorAction SilentlyContinue
  }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed:" -ForegroundColor Red
  foreach ($f in $failures) { Write-Host "  - $f" }
  exit 1
}
Write-Host "slot: $checks checks passed" -ForegroundColor Green
exit 0
