#!/usr/bin/env pwsh
<#
.SYNOPSIS
  After a green gate (roadmap T217; docs/ci/gate.md): main fast-forwarded to
  the gated tip, the release binaries copied out, installed into the local folder, the game author's
  SDK exported, the structure raises folded. The push is a switch it never takes by itself.

.DESCRIPTION
      pwsh tools/after-gate.ps1 -Gate <gate worktree> -Main <primary checkout> -Verdict <logs>/<batch>-gate.verdict.json
                                -CopyTo <dir> [-Install <dir>] [-Sdk <dir>] [-Trailer <line>] [-Push]

  It refuses (exit 2) unless the verdict file tools/gate.ps1 wrote says green and names the commit
  the gate worktree is at now, the gate worktree is clean at that commit (no tracked change, no
  untracked file git does not ignore, no unfinished merge), and -Main is on main and that commit is
  ahead of it: the binaries it installs are the ones the gate built from that very commit, which is
  what makes the fast-forward the merge (what-to-run.md, the persistent gate worktree).

  In order, each reported on one line:
    1. main fast-forwarded to the gated tip (`git merge --ff-only`; never a merge commit, never a reset);
    2. `<Gate>/build/<Preset>/bin` copied whole to -CopyTo: the next batch's "main" side of a pair.
       -CopyTo is cleared first when it holds this script's marker (`.after-gate-copy`), and refused
       when it holds anything else or overlaps the gate worktree or main; beside the copy, `kept.json`
       records the commit, the batch, the engine-view's SHA-256 and the verdict's budgets with their
       pair chains, which the next gate's budgets read to pair against it (T253, -BudgetPrevious),
       and the verdict's occupancy column, whose red the occupancy pair refuses (T328);
    3. installed into -Install (default `<local folder>/bin-interactive`, the local folder being
       $env:ENGINE_LOCAL_ROOT or the folder beside the primary checkout, tools/lib/LocalRoot.psm1):
       every `engine-*` executable and its symbols, the game modules, the shell. A file in use by a
       running session is reported as NOT INSTALLED and left as it is: never forced, never a process
       stopped. Each installed file is compared with its source by hash;
    4. the SDK exported from the gate worktree (`tools/export-game-sdk.ps1`) into -Sdk (default
       `<local folder>/sdk/<short sha>`), run in `<verdict's folder>/<batch>-sdk-export.cwd`, never
       in the gate worktree;
    5. the structure raises folded on main (`tools/structure-check.ps1 -Rebaseline`, AGENTS.md
       "Ceilings for structure") and committed, when there are any;
    6. every parted test's rows of cmake/test-costs.txt written from the gate's msvc-debug logs, its
       second looks included, and the waits their end-to-end tests' children made taken off by the
       holds logs beside them (tools/test-costs.ps1 -Holds; T250, T273), for each test every part of which has
       its cases there, checked by the configure's own refusal (-Predict -Budget) and committed on
       main; a part past the work a part has leaves main's table alone and fails the step, and so
       does a table main holds a change of its own to, which is left as it is;
    7. pushed only with -Push, and only when every step of the merge before it (1 to 5) did what it
       says. The cost table's step never holds the push: whatever fails there leaves main's table as
       the gate tested it, so main is the merge either way, and the failure is named and exits 1.
  Exit 0 when every step did what it says, 1 when one did not (each named), 2 when it refused.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Gate,
  [Parameter(Mandatory)][string]$Main,
  [Parameter(Mandatory)][string]$Verdict,
  [Parameter(Mandatory)][string]$CopyTo,
  [string]$Install = '',
  [string]$Sdk = '',
  [string]$Preset = 'msvc-release',
  [string]$Trailer = '',
  [switch]$Push
)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/Gate.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/LocalRoot.psm1') -Force

function Invoke-Git([string]$dir) { $o = & git -C $dir @args 2>&1; [pscustomobject]@{ Code = $LASTEXITCODE; Out = (@($o) -join "`n").Trim() } }

$Gate = (Resolve-Path -LiteralPath $Gate).Path
$Main = (Resolve-Path -LiteralPath $Main).Path
if (-not (Test-Path -LiteralPath $Verdict)) { "after-gate: no verdict file at $Verdict"; exit 2 }
$v = Get-Content -LiteralPath $Verdict -Raw | ConvertFrom-Json
$tip = (Invoke-Git $Gate rev-parse HEAD).Out
# A follow-up's counts, first, whatever comes after (T271): the tests each suite ran under its
# reach, and what each alternative selected before the suites ran. Gate b82b ran no water under a
# reach that named it, and that was read in its logs by hand after the fast-forward.
if ($v.PSObject.Properties['reach'] -and $v.reach) {
  $ran = @('msvc-debug', 'msvc-minimal', 'msvc-no-ecs', 'msvc-release' | ForEach-Object {
    $s = if ($v.PSObject.Properties['suites'] -and $v.suites -and $v.suites.PSObject.Properties[$_]) { $v.suites.$_ } else { $null }
    "$_ $(if (-not $s) { 'no suite' } elseif ($s.PSObject.Properties['tests']) { "$($s.tests)" } else { 'not recorded' })" })
  "after-gate: $($v.batch) is a follow-up under -Reach '$($v.reach)'; tests its suites ran: $($ran -join ', ')"
  if ($v.PSObject.Properties['reach_counts'] -and $v.reach_counts) {
    foreach ($a in $v.reach_counts.PSObject.Properties) {
      "after-gate:   '$($a.Name)' selected $(@($a.Value.PSObject.Properties | ForEach-Object { "$(if ($null -eq $_.Value) { 'not counted' } else { $_.Value }) in $($_.Name)" }) -join ', ')"
    }
  } else { 'after-gate:   its alternatives were not counted (a verdict from before T271)' }
}
if (-not $v.green) {
  # Every step that is neither green nor skipped, by state (T220-L1), so the refusal never names nothing.
  $steps = if ($v.PSObject.Properties['states']) { Get-OpenStepsText $v.states } else { '' }
  $open = if ($steps) { "; steps $steps" } else { '' }
  $complete = if ($v.PSObject.Properties['inconclusive'] -and @($v.inconclusive).Count -and -not @($v.red).Count) { '; tools/gate.ps1 -Completes can complete what is inconclusive' } else { '' }
  "after-gate: the gate $($v.batch) was not green (red: $(@($v.red) -join '; ')$open$complete); nothing done"; exit 2
}
# A folded verdict (tools/gate.ps1 -Completes, T220) is read like any other; each step's source is said.
if ($v.PSObject.Properties['completes'] -and $v.completes -and $v.PSObject.Properties['sources']) {
  "after-gate: $($v.batch) completes $($v.completes): $(@($v.sources.PSObject.Properties | ForEach-Object { "$($_.Name) from $(@($_.Value | ForEach-Object { "$($_.batch) $($_.ended)" }) -join ' + ')" }) -join '; ')"
}
# Budgets carried by their bytes from an earlier verdict (T252) are said too: no flight of this gate's.
if ($v.PSObject.Properties['budgets'] -and $v.budgets -and $v.budgets.PSObject.Properties['carried_from'] -and $v.budgets.carried_from) {
  "after-gate: $($v.batch)'s budgets were carried from $($v.budgets.carried_from) ($($v.budgets.carried_batch)): the same release engine-view and inputs, byte for byte past the build stamp (T258)"
}
# The binaries it installs are the gate worktree's, so that tree must be exactly the gated commit
# (T217-H1): no tracked change, no untracked file git does not ignore, no unfinished merge.
try { $gateDirt = @(Get-WorktreeDirt -Root $Gate) } catch { "after-gate: $($_.Exception.Message); nothing done"; exit 2 }
if ($gateDirt) { "after-gate: the gate worktree $Gate is not clean at its HEAD ($(@($gateDirt | Select-Object -First 5) -join '; ')); nothing done"; exit 2 }
if ($v.tip -ne $tip) { "after-gate: the verdict is for $($v.tip) and the gate worktree is at $tip; nothing done"; exit 2 }
$branch = (Invoke-Git $Main rev-parse --abbrev-ref HEAD).Out
if ($branch -ne 'main') { "after-gate: $Main is on '$branch', not main; nothing done"; exit 2 }
$already = (Invoke-Git $Main merge-base --is-ancestor $tip HEAD).Code -eq 0   # a second run, after the fold
if (-not $already -and (Invoke-Git $Main merge-base --is-ancestor HEAD $tip).Code -ne 0) { "after-gate: main is not an ancestor of $tip; a fast-forward cannot reach it; nothing done"; exit 2 }
$logs = Split-Path -Parent (Resolve-Path -LiteralPath $Verdict).Path
$short = $tip.Substring(0, 8)
$problems = New-Object System.Collections.Generic.List[string]
"after $($v.batch): gate tip $short; untracked or changed in main: $(@((Invoke-Git $Main status --porcelain).Out -split "`n" | Where-Object { $_ })).Count)"

# 1. The fast-forward.
if ($already) { "MAIN already holds ${short}:$((Invoke-Git $Main log --oneline -1).Out)" }
else {
  $ff = Invoke-Git $Main merge --ff-only $tip
  if ($ff.Code -ne 0 -or (Invoke-Git $Main rev-parse HEAD).Out -ne $tip) { "MAIN not fast-forwarded: $($ff.Out)"; exit 1 }
  "MAIN $((Invoke-Git $Main log --oneline -1).Out)"
}

# 2. The copy out of the tree, into a directory that holds this copy and nothing older (T217-L6):
# cleared first when it is one this script wrote (its marker file), refused when it holds anything
# else, a file that cannot be removed or copied named, and no wildcard in any path.
$bin = [IO.Path]::GetFullPath((Join-Path $Gate "build/$Preset/bin"))
$CopyTo = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CopyTo)
$copyMarker = Join-Path $CopyTo '.after-gate-copy'
$sep = [IO.Path]::DirectorySeparatorChar
$copyInside = @($Gate, $Main | Where-Object {
  $treeSlash = $_.TrimEnd($sep) + $sep; $copySlash = $CopyTo.TrimEnd($sep) + $sep
  $copySlash.StartsWith($treeSlash, [StringComparison]::OrdinalIgnoreCase) -or $treeSlash.StartsWith($copySlash, [StringComparison]::OrdinalIgnoreCase) })
if (-not (Test-Path -LiteralPath $bin)) { $problems.Add("no $Preset binaries at $bin"); "COPY skipped: no $bin" }
elseif ($copyInside) { $problems.Add("copy: -CopyTo overlaps $($copyInside -join ', ')"); "COPY refused: -CopyTo $CopyTo overlaps $($copyInside -join ', ')" }
else {
  try {
    if (Test-Path -LiteralPath $CopyTo) {
      $old = @(Get-ChildItem -LiteralPath $CopyTo -Force)
      if ($old.Count -and -not (Test-Path -LiteralPath $copyMarker)) {
        throw "$CopyTo holds $($old.Count) entries and no .after-gate-copy, so it is not a copy this script made; give a new or empty directory"
      }
      foreach ($o in $old) {
        try { Remove-Item -LiteralPath $o.FullName -Recurse -Force } catch { throw "could not clear $($o.FullName): $($_.Exception.Message)" }
      }
    }
    New-Item -ItemType Directory -Force -Path $CopyTo | Out-Null
    Set-Content -LiteralPath $copyMarker "the release binaries of $tip, copied by tools/after-gate.ps1 from $bin"
    foreach ($item in Get-ChildItem -LiteralPath $bin -Force) {
      try { Copy-Item -LiteralPath $item.FullName -Destination $CopyTo -Recurse -Force } catch { throw "could not copy $($item.FullName): $($_.Exception.Message)" }
    }
    "COPY $(@(Get-ChildItem -LiteralPath $CopyTo -File -Recurse -Force | Where-Object { $_.FullName -ne $copyMarker }).Count) files to $CopyTo"
    # What the next gate's budgets pair against (T253; tools/lib/FrameBudget.psm1, Read-KeptBinary):
    # the commit, the batch, the copied engine-view's SHA-256, and this gate's budgets, with how
    # many merges in a row, this one included, had them completed by a pair; and the occupancy
    # column's state, which the occupancy pair reads to refuse a binary merged past its red (T328).
    Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
    $keptExe = Find-KeptEngineView -Dir $CopyTo
    if ($keptExe) {
      $vb = if ($v.PSObject.Properties['budgets']) { $v.budgets } else { $null }
      $vo = if ($v.PSObject.Properties['occupancy']) { $v.occupancy } else { $null }
      $rec = New-KeptRecord -Exe $keptExe -Commit $tip -Batch "$($v.batch)" -Verdict (Split-Path -Leaf $Verdict) -Budgets $vb -Occupancy $vo
      [IO.File]::WriteAllText((Join-Path $CopyTo 'kept.json'), ($rec | ConvertTo-Json -Depth 5), (New-Object System.Text.UTF8Encoding($false)))
      "KEPT engine-view $($rec.engine_view_sha256.Substring(0, 16)), budgets $(if ($rec.budgets.state) { $rec.budgets.state } else { 'not in the verdict' }), pair chains $(if ($rec.budgets.pair_chains.Count) { @($rec.budgets.pair_chains.Keys | ForEach-Object { "$_ $($rec.budgets.pair_chains[$_])" }) -join ', ' } else { 'none' }), occupancy $(if ($rec.occupancy.state) { $rec.occupancy.state } else { $rec.occupancy.recorded })"
    }
  } catch { "COPY failed: $($_.Exception.Message)"; $problems.Add("copy: $($_.Exception.Message)") }
}

# 3. The install: a file in use is reported and left, never forced.
$local = Get-EngineLocalRoot -From $Main
if (-not $Install) { $Install = if ($local) { Join-Path $local 'bin-interactive' } else { '' } }
if (-not $Install) { $problems.Add('no install folder: give -Install or set ENGINE_LOCAL_ROOT'); 'INSTALL skipped: no folder' }
elseif (Test-Path -LiteralPath $bin) {
  New-Item -ItemType Directory -Force -Path $Install, (Join-Path $Install 'game') | Out-Null
  $files = @(Get-ChildItem -LiteralPath $bin -File | Where-Object { $_.Name -like 'engine-*' -and $_.Extension -in '.exe', '.pdb', '' })
  $files += @(Get-ChildItem -LiteralPath (Join-Path $bin 'game') -File -Filter '*.dll' -ErrorAction SilentlyContinue)
  $shell = [IO.Path]::GetFullPath((Join-Path $Gate "build/$Preset/shell"))
  if (Test-Path -LiteralPath $shell) { $files += @(Get-ChildItem -LiteralPath $shell -File -Recurse) }
  $done = 0
  foreach ($f in $files) {
    $rel = if ($f.FullName.StartsWith($bin, [StringComparison]::OrdinalIgnoreCase)) { $f.FullName.Substring($bin.Length).TrimStart('\', '/') }
           else { Join-Path 'shell' $f.FullName.Substring($shell.Length).TrimStart('\', '/') }
    $dst = Join-Path $Install $rel
    try {
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
      Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
      if ((Get-FileHash -LiteralPath $dst).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) { throw 'the copy differs from its source' }
      $done++
    } catch { "NOT INSTALLED $rel : $($_.Exception.Message)"; $problems.Add("not installed: $rel") }
  }
  "INSTALL $done of $($files.Count) files into $Install"
}

# 4. The SDK, exported from the gate worktree whose binaries it carries.
if (-not $Sdk) { $Sdk = if ($local) { Join-Path (Join-Path $local 'sdk') $short } else { '' } }
if (-not $Sdk) { $problems.Add('no SDK folder: give -Sdk or set ENGINE_LOCAL_ROOT'); 'SDK skipped: no folder' }
else {
  # Its working directory is a folder of its own beside the verdict, never the gate worktree: a
  # relative write of the export's would join the next gate's baseline unseen (T217-H1).
  $sdkCwd = Join-Path $logs "$($v.batch)-sdk-export.cwd"
  New-Item -ItemType Directory -Force -Path $sdkCwd | Out-Null
  $Sdk = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Sdk)
  $code = Start-GateProcess -Script (Join-Path $Gate 'tools/export-game-sdk.ps1') -Arguments @('-Preset', $Preset, '-Out', $Sdk) -Log (Join-Path $logs "$($v.batch)-sdk-export.log") -WorkingDirectory $sdkCwd
  "SDK export exit $code -> $Sdk"
  if ($code -ne 0) { $problems.Add("SDK export exit $code") }
  $sdkLeft = @(Get-ChildItem -LiteralPath $sdkCwd -Force | ForEach-Object { $_.Name })
  if ($sdkLeft) { "SDK export left $($sdkLeft -join ', ') in its working directory $sdkCwd" }
}

# 5. The structure raises, folded on main and committed.
$raises = @(Get-ChildItem -LiteralPath (Join-Path $Main 'tools/structure-raises') -File -Filter '*.json' -ErrorAction SilentlyContinue)
if ($raises.Count -eq 0) { 'FOLD nothing: no raise file on main' }
else {
  $code = Start-GateProcess -Script (Join-Path $Main 'tools/structure-check.ps1') -Arguments @('-Rebaseline') -Log (Join-Path $logs "$($v.batch)-fold.log") -WorkingDirectory $Main
  if ($code -ne 0) { "FOLD failed (exit $code; $logs)"; $problems.Add("fold exit $code") }
  else {
    $add = Invoke-Git $Main add -A -- tools/structure-ceilings.json tools/structure-raises
    $msg = "Fold $($v.batch)'s raises into the structure ceilings"
    if ($Trailer) { $msg += "`n`n$Trailer" }
    $c = Invoke-Git $Main commit -q -m $msg -- tools/structure-ceilings.json tools/structure-raises
    if ($add.Code -ne 0 -or $c.Code -ne 0) { "FOLD not committed: $($add.Out) $($c.Out)"; $problems.Add('fold not committed') }
    else { "FOLD $($raises.Count) raise file(s): $((Invoke-Git $Main log --oneline -1).Out)" }
  }
}

# 6. The parted tests' rows of the cost table from this gate's msvc-debug logs, its second looks
# included (T250): a part that gave up waiting for the card left no case in the suite's own log, and
# batch 82's ledger, done by hand, lost 29 files reading that log alone. A test is written only when
# every one of its parts has a record with a doctest summary in these logs, so a follow-up's narrower
# run rewrites the tests it ran whole and keeps the rest. The new table is checked with the
# configure's own refusal (`test-costs.ps1 -Predict -Budget`, engine_check_part_budget): a part past
# the work a part has leaves main's table as it was, keeps the new one beside the verdict and fails
# the step, since committing it would stop every configure of main until someone raised the PARTS.
# Its failures are kept apart from the merge's (`$costProblems`): main's table is the gated one
# whenever this step fails, so a failure here is named and exits 1 but never holds the push.
$costProblems = New-Object System.Collections.Generic.List[string]
$tableRel = 'cmake/test-costs.txt'
$tableDirt = (Invoke-Git $Main status --porcelain -- $tableRel).Out
$costLogs = @()
if ($v.PSObject.Properties['suites'] -and $v.suites -and $v.suites.PSObject.Properties['msvc-debug'] -and $v.suites.'msvc-debug'.PSObject.Properties['logs']) {
  $costLogs = @($v.suites.'msvc-debug'.logs | Where-Object { $_ -and (Test-Path -LiteralPath $_) })
}
$dbgBuild = Join-Path $Gate 'build/msvc-debug'
$readCache = { param($name) $c = Join-Path $dbgBuild 'CMakeCache.txt'
  if (Test-Path -LiteralPath $c) { foreach ($line in [IO.File]::ReadLines($c)) { if ($line -match "^${name}:[A-Z]+=(.+)$") { return $Matches[1].Trim() } } }; '' }
if (-not $costLogs) { 'COSTS nothing: the verdict keeps no msvc-debug log' }
elseif ($tableDirt) {
  # A change of main's own to the table would be read as the gate's base and committed with it.
  "COSTS refused: main's $tableRel has a change of its own ($tableDirt); the table is left as it is"
  $costProblems.Add("costs: main's table has a change of its own")
}
else {
  $partsOf = @{}   # a name in brackets (CMake up to 4.3) or quoted (from 4.4, roadmap T385)
  foreach ($tf in @(Get-ChildItem -LiteralPath $dbgBuild -Recurse -File -Filter 'CTestTestfile.cmake' -ErrorAction SilentlyContinue | Where-Object { $_.FullName -notmatch '[\\/]_deps[\\/]' })) {
    foreach ($line in [IO.File]::ReadLines($tf.FullName)) {
      if ($line -match '^\s*add_test\(\s*(?:\[=\[|")(([A-Za-z0-9_.]+)\.\d+)(?:\]=\]|").*--source-file=') { $partsOf[$Matches[2]] = @($partsOf[$Matches[2]]) + $Matches[1] | Where-Object { $_ } }
    }
  }
  $ran = @{}
  foreach ($l in $costLogs) { foreach ($r in (Read-CTestLog -Path $l)) { if ($r.Summary -and $r.Status -in 'passed', 'failed') { $ran[$r.Name] = $true } } }
  $whole = @($partsOf.Keys | Sort-Object | Where-Object { -not @($partsOf[$_] | Where-Object { -not $ran.ContainsKey($_) }).Count })
  if (-not $whole) { "COSTS nothing: no parted test of $dbgBuild has every part's cases in the gate's msvc-debug logs" }
  else {
    $newTable = Join-Path $logs "$($v.batch)-test-costs.txt"
    Copy-Item -LiteralPath (Join-Path $Main 'cmake/test-costs.txt') -Destination $newTable -Force
    $tc = Join-Path $Gate 'tools/test-costs.ps1'
    $label = "$($v.batch)-msvc-debug"
    $costArgs = @('-Log', ($costLogs -join ','), '-Label', (@($costLogs | ForEach-Object { $label }) -join ','), '-Tests', ($whole -join ','), '-BuildDir', $dbgBuild, '-Out', $newTable)
    # Each kept log's run wrote its holds beside it (`<batch>-<preset>-<tag>-LastTest-<time>.log` and
    # `<batch>-<preset>-<tag>-holds.jsonl`): with them an end-to-end part's children's waits come off
    # its rows, so its rows are its work (T273).
    $costHolds = @($costLogs | ForEach-Object { $_ -replace '-LastTest-[^\\/]*\.log$', '-holds.jsonl' } | Where-Object { $_ -match '-holds\.jsonl$' -and (Test-Path -LiteralPath $_) } | Select-Object -Unique)
    if ($costHolds) { $costArgs += @('-Holds', ($costHolds -join ',')) }
    $code = Start-GateProcess -Script $tc -Arguments $costArgs -Log (Join-Path $logs "$($v.batch)-test-costs.log") -WorkingDirectory $logs
    $budget = & $readCache 'ENGINE_TEST_WORK_TIMEOUT_S'; if (-not $budget) { $budget = '600' }
    $predictArgs = @('-Predict', '-BuildDir', $dbgBuild, '-Table', $newTable, '-Budget', $budget)
    $cmakeExe = & $readCache 'CMAKE_COMMAND'; if ($cmakeExe) { $predictArgs += @('-Cmake', $cmakeExe) }
    $pcode = if ($code -eq 0) { Start-GateProcess -Script $tc -Arguments $predictArgs -Log (Join-Path $logs "$($v.batch)-test-costs-predict.log") -WorkingDirectory $logs } else { -1 }
    $predicted = if (Test-Path -LiteralPath (Join-Path $logs "$($v.batch)-test-costs-predict.log")) { @(Get-Content -LiteralPath (Join-Path $logs "$($v.batch)-test-costs-predict.log")) } else { @() }
    if ($code -ne 0) { "COSTS failed: test-costs.ps1 exited $code ($logs)"; $costProblems.Add("costs: the table's writer exited $code") }
    elseif ($pcode -eq 3) {
      $predicted | Where-Object { $_ -like 'OVER *' } | ForEach-Object { "COSTS $_" }
      "COSTS not committed: by the new table a part is past the $budget s of work a part has, so main keeps its table; the new one is $newTable"
      $costProblems.Add('costs: a part past the work budget by the new table')
    }
    elseif ($pcode -ne 0) { "COSTS failed: the prediction exited $pcode ($logs)"; $costProblems.Add("costs: the prediction exited $pcode") }
    elseif ([IO.File]::ReadAllText($newTable) -ceq [IO.File]::ReadAllText((Join-Path $Main 'cmake/test-costs.txt'))) { "COSTS unchanged: $($whole -join ', ') from $($costLogs.Count) log(s)" }
    else {
      Copy-Item -LiteralPath $newTable -Destination (Join-Path $Main 'cmake/test-costs.txt') -Force
      $msg = "Gate $($v.batch)'s test costs: $($whole -join ', ') from its msvc-debug logs`n`nEvery part's file seconds from the suite's log and its second looks (tools/after-gate.ps1, T250); within the $budget s of work a part has by the configure's own deal."
      if ($Trailer) { $msg += "`n`n$Trailer" }
      $c = Invoke-Git $Main commit -q -m $msg -- $tableRel
      if ($c.Code -ne 0) {
        # The table was clean before the copy (above), so HEAD's is the one to put back.
        $back = Invoke-Git $Main checkout HEAD -- $tableRel
        "COSTS not committed: $($c.Out); main's table $(if ($back.Code -eq 0) { 'put back as HEAD has it' } else { "NOT put back: $($back.Out)" })"
        $costProblems.Add('costs not committed')
      }
      else { $predicted | Where-Object { $_ -match '^\S+: \d+ files' } | ForEach-Object { "COSTS $_" }; "COSTS $((Invoke-Git $Main log --oneline -1).Out)" }
    }
  }
}

# 7. The push, only when asked and only when every step of the merge before it did what it says
# (T217-M1). The cost table's step is not one of them: a failure there leaves main's table as the
# gate tested it (above), so it is named below and does not hold the merge's push.
if ($Push -and $problems.Count -eq 0) {
  $p = Invoke-Git $Main push origin main
  if ($p.Code -ne 0) { "PUSH failed: $($p.Out)"; $problems.Add('push') }
  else { "PUSH main to origin$(if ($costProblems.Count) { " (the cost table's step failed and changed nothing on main, so it held nothing)" })" }
} elseif ($Push) { "PUSH not taken: an earlier step did not do what it says ($($problems -join '; ')); main is ahead of origin until someone pushes it" }
else { 'PUSH not taken (-Push not given): main is ahead of origin until someone pushes it' }

$problems.AddRange($costProblems)
if ($problems.Count) { "AFTER exit 1: $($problems -join '; ')"; exit 1 }
'AFTER exit 0'
exit 0
