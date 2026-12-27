# The merge gate's judgement (roadmap T217; docs/ci/gate.md): reading a
# kept CTest log record by record, a suite's verdict from its logs and not from a console, the
# integrity read, the filters a batch and a follow-up use, the litter check, and starting a leg as
# a process of its own. tools/gate.ps1 drives it; tools/gate.Tests.ps1 tests it over a throwaway
# repository with stand-in commands.

Set-StrictMode -Version 3.0

# The release suite's set: the apps' end-to-end tests, a test's parts (engine_view.1 to .8, T399)
# and its device half (engine_cli.gpu, T170). CTest's regex has no \d.
$script:ReleaseFilter = '^engine_(view|editor|host|cli|content)(\.([0-9]+|gpu))?$'
# The weaker card's set (T162): the renderer's parts, the water's (three since T268; the bare name
# alone was the set until gate b82b ran no water as that card, T270), the live water's and the
# collision draw's device parts (since batch 87: their cases hold the device to lack what the
# profile removes, W295, and only a run that sets the profile makes that check assert) and the
# CLI's device half.
$script:WeakerCardFilter = '^(renderer\.[0-9]+|water(\.[0-9]+)?|water_live\.gpu|scene_collision\.gpu|engine_cli\.gpu)$'

function Get-GateFilters {
  <#
  .SYNOPSIS
    The CTest filter each Windows suite runs with: everything (empty) for a batch's gate, or the
    follow-up's reach anchored whole in the three wave-one suites, with what -Added gives a preset
    (regex fragments, Get-ReachAdded's) as further alternatives (T235). The release suite always
    runs the apps' end-to-end set, which is what it is in the gate for.
  #>
  param([string]$Reach = '', [System.Collections.IDictionary]$Added = @{})
  $wave1 = { param($p) if (-not $Reach) { return '' }
    $more = @(if ($Added.Contains($p)) { @($Added[$p]) | Where-Object { $_ } })
    "^($(@(@($Reach) + $more) -join '|'))$" }
  [ordered]@{
    'msvc-debug'   = (& $wave1 'msvc-debug')
    'msvc-minimal' = (& $wave1 'msvc-minimal')
    'msvc-no-ecs'  = (& $wave1 'msvc-no-ecs')
    'msvc-release' = $script:ReleaseFilter
  }
}

function Get-ReachAdded {
  <#
  .SYNOPSIS
    What a follow-up's wave one runs beside its reach (T235): the tests that need no driver and that
    a change of any kind can fail, so that a follow-up's Windows half and its Linux half (whose
    containers run everything) disagree about nothing a page or a script can cause. Batch 76's
    second gate had a reach of engine_view's parts over a mend that also added two sentences to a
    page; no Windows suite ran structure_check, the three containers failed on it alone, and a third
    gate was run for a 480-byte raise file.
      - In every wave-one preset, the checks every `tools/dev.ps1 test -Affected` selects (its
        always-run set, read from tools/lib/Affected.psm1 so the two lists are one): the lint, the
        licences, the documentation check, the structure check, the shader pool's check.
      - In msvc-debug alone, the tools' own tests (`^tools\.`) that open no device (`-LE gpu`),
        listed there by ctest, less tools.gate_scenarios and tools.game_sdk_refusals: the scripts
        are the same in every configuration, so one preset runs them, and the scenarios and the SDK
        exporter's refusals (T489) are minutes of scripts that a follow-up which touches them names
        in its reach.
  .OUTPUTS
    Added (preset -> regex fragments, each a test name escaped for CTest), Names (preset -> test
    names), Faults (why a list could not be had).
  #>
  param([Parameter(Mandatory)][System.Collections.IDictionary]$Builds)
  $affected = Import-Module (Join-Path $PSScriptRoot 'Affected.psm1') -PassThru -DisableNameChecking
  $always = @(& $affected { $script:AlwaysTests })
  # CTest's regex: a dot escaped is a dot, and no other character a test name holds is special.
  $escape = { param($n) $n -replace '([.+*?^$()\[\]{}|\\])', '\$1' }
  $added = [ordered]@{}; $names = [ordered]@{}
  $faults = New-Object System.Collections.Generic.List[string]
  foreach ($p in $Builds.Keys) {
    $list = @($always)
    if ($p -eq 'msvc-debug') {
      $tools = Get-CTestList -BuildDir $Builds[$p] -Regex '^tools\.' -Extra @('-LE', 'gpu')
      if ($null -eq $tools.Count) { $faults.Add("the tools' tests in ${p}: $($tools.Why)") }
      else { $list += @($tools.Names | Where-Object { $_ -notin 'tools.gate_scenarios', 'tools.game_sdk_refusals' }) }
    }
    $names[$p] = $list
    $added[$p] = @($list | ForEach-Object { & $escape $_ })
  }
  [pscustomobject]@{ Added = $added; Names = $names; Faults = $faults.ToArray() }
}

function Get-WeakerCardFilter { $script:WeakerCardFilter }

function Get-ReachFault {
  <#
  .SYNOPSIS
    Why a follow-up's reach cannot be run, or '' when it can. CTest's regex is CMake's, which has
    no \d, \w, \s or \b: a backslash before a letter is that letter, so `water\.\d` asks for a test
    named "water.d", selects nothing, and the follow-up is green over no test (gate b82b, T270).
  #>
  param([string]$Reach = '')
  $m = [regex]::Match($Reach, '\\[dDwWsSbB]')
  if ($m.Success) {
    return "gate: -Reach holds $($m.Value), which CTest's regex does not have (it reads the letter, so the alternative selects no test); write [0-9], [A-Za-z0-9_] or the characters meant"
  }
  ''
}

function Split-ReachAlternatives {
  <#
  .SYNOPSIS
    A reach's top-level alternatives: split at every `|` outside parentheses and brackets and not
    after a backslash, each as written (`water\.[0-9]+|(a|b)` is `water\.[0-9]+` and `(a|b)`). An
    empty alternative stays, since it selects nothing and is a typing error to name (T271).
  #>
  param([string]$Reach = '')
  $alts = New-Object System.Collections.Generic.List[string]
  $sb = New-Object System.Text.StringBuilder
  $depth = 0; $inClass = $false; $escaped = $false
  foreach ($ch in $Reach.ToCharArray()) {
    if ($escaped) { $escaped = $false }
    elseif ($ch -eq [char]'\') { $escaped = $true }
    elseif ($inClass) { if ($ch -eq [char]']') { $inClass = $false } }
    elseif ($ch -eq [char]'[') { $inClass = $true }
    elseif ($ch -eq [char]'(') { $depth++ }
    elseif ($ch -eq [char]')') { if ($depth -gt 0) { $depth-- } }
    elseif ($ch -eq [char]'|' -and $depth -eq 0) { $alts.Add($sb.ToString()); [void]$sb.Clear(); continue }
    [void]$sb.Append($ch)
  }
  $alts.Add($sb.ToString())
  # Unrolled, one alternative an object: callers collect it with @().
  $alts.ToArray()
}

function Get-CTestCommand {
  <#
  .SYNOPSIS
    The ctest a configured build tree was configured with (its CMakeCache.txt's CMAKE_CTEST_COMMAND),
    else a ctest on PATH, else ''. The gate's own process has no developer environment (tools/dev.ps1
    imports it in each of its own processes), so PATH alone would find none on this machine.
  #>
  param([Parameter(Mandatory)][string]$BuildDir)
  $cache = Join-Path $BuildDir 'CMakeCache.txt'
  if (Test-Path -LiteralPath $cache) {
    foreach ($line in [IO.File]::ReadLines($cache)) { if ($line -match '^CMAKE_CTEST_COMMAND:[A-Z]+=(.+)$') { return $Matches[1].Trim() } }
  }
  $c = Get-Command ctest -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($c) { $c.Source } else { '' }
}

function Get-CTestList {
  <#
  .SYNOPSIS
    The tests `ctest -N -R <regex>` lists in a build tree (with -Extra, more of ctest's arguments:
    `-LE gpu`), read by CTest itself, whose regex is the one a suite's filter is read by (T270, T271).
    Count is $null and Why says why when the list could not be had: no ctest, an exit other than 0,
    no "Total Tests:" line, or a regex CTest could not compile (it says so and lists none, exit 0).
  #>
  param([Parameter(Mandatory)][string]$BuildDir, [Parameter(Mandatory)][string]$Regex, [string[]]$Extra = @())
  $none = { param($why) [pscustomobject]@{ Count = $null; Names = @(); Why = $why } }
  $ctest = Get-CTestCommand -BuildDir $BuildDir
  if (-not $ctest) { return (& $none "no ctest for $BuildDir (no CMakeCache.txt naming one, none on PATH)") }
  $a = @('--test-dir', $BuildDir, '-N', '-R', $Regex) + $Extra
  # A stand-in ctest (the gate's tests) is a script, started as a process of its own as a real one is.
  $text = @(if ($ctest -like '*.ps1') { & (Get-Process -Id $PID).Path -NoProfile -File $ctest @a 2>&1 } else { & $ctest @a 2>&1 }) | ForEach-Object { "$_" }
  $code = $LASTEXITCODE
  $bad = @($text | Where-Object { $_ -match 'RegularExpression::compile' })
  if ($bad) { return (& $none "CTest cannot compile ^...$ of it: $($bad[0].Trim())") }
  $total = @($text | Where-Object { $_ -match '^Total Tests: (\d+)' } | ForEach-Object { [int]($_ -replace '^Total Tests: (\d+).*$', '$1') })
  # A count, not a truth: `@(0)` is false in PowerShell, and "Total Tests: 0" is the answer T271 is for.
  if ($code -ne 0 -or $total.Count -eq 0) { return (& $none "ctest -N exited $code$(if ($total.Count -eq 0) { ' with no Total Tests line' }) in $BuildDir") }
  $names = @($text | Where-Object { $_ -match '^\s*Test\s+#\d+: \S' } | ForEach-Object { ($_ -replace '^\s*Test\s+#\d+: (\S+).*$', '$1') })
  [pscustomobject]@{ Count = $total[0]; Names = $names; Why = '' }
}

function Get-ReachSelection {
  <#
  .SYNOPSIS
    What a follow-up's reach selects, counted before a suite runs (T271): each top-level alternative,
    anchored as the suites anchor the reach (`^(<alternative>)$`), listed by `ctest -N -R` in every
    build given (the wave-one presets). One that lists no test in any of them is Empty: a test
    renamed, a part count that moved or a typing error, which would otherwise run its suites over
    nothing and read green. One that could not be counted is a Fault, never a pass.
  .OUTPUTS
    Record (alternative -> preset -> count, $null where not counted), Lines, Empty, Faults.
  #>
  param([Parameter(Mandatory)][string]$Reach, [Parameter(Mandatory)][System.Collections.IDictionary]$Builds)
  $record = [ordered]@{}
  $lines = New-Object System.Collections.Generic.List[string]
  $empty = New-Object System.Collections.Generic.List[string]
  $faults = New-Object System.Collections.Generic.List[string]
  foreach ($alt in (Split-ReachAlternatives $Reach)) {
    $counts = [ordered]@{}
    $any = $false; $fault = $false
    foreach ($p in $Builds.Keys) {
      $c = Get-CTestList -BuildDir $Builds[$p] -Regex "^($alt)$"
      $counts[$p] = $c.Count
      if ($null -eq $c.Count) { $fault = $true; $faults.Add("'$alt' in ${p}: $($c.Why)") } elseif ($c.Count -gt 0) { $any = $true }
    }
    $record[$alt] = $counts
    $lines.Add("REACH '$alt' selects " + ((@($counts.Keys) | ForEach-Object { "$(if ($null -eq $counts[$_]) { 'NOT COUNTED' } else { $counts[$_] }) in $_" }) -join ', '))
    if (-not $any -and -not $fault) { $empty.Add($alt) }
  }
  [pscustomobject]@{ Record = $record; Lines = $lines.ToArray(); Empty = $empty.ToArray(); Faults = $faults.ToArray() }
}

function ConvertTo-NameFilter {
  <#
  .SYNOPSIS
    One CTest filter selecting exactly the tests named, `^(a|b\.1)$`, each name escaped for CTest's
    regex (a dot escaped is a dot; T235's escape), or '' for no names.
  #>
  param([string[]]$Names = @())
  $escape = { param($n) $n -replace '([.+*?^$()\[\]{}|\\])', '\$1' }
  $list = @($Names | Where-Object { $_ } | ForEach-Object { & $escape $_ })
  if (-not $list.Count) { return '' }
  "^($($list -join '|'))$"
}

# The longest filter the split line hands one suite (T286): a Windows command line holds 32,767
# characters, so a list past this runs the suite whole, as today's line does, rather than meet it.
# (CTest's regex is not the nearer limit: VS 18's ctest compiled and matched a list of 1,401 names,
# 30,001 characters, on 2026-12-04.)
$script:SplitFilterMost = 24000

function Get-SplitPlan {
  <#
  .SYNOPSIS
    The split line's two halves of each off-configuration's suite (T286; docs/ci/parts-and-the-line.md,
    "The line the gate runs"): its device tests (labelled `gpu`, less the `config_invariant` ones,
    which an off-configuration runs with no driver) for wave two beside release's, and everything else
    for wave one beside msvc-debug's suite, each as a filter of names listed by the build tree's own
    ctest under the suite's filter. A preset whose lists cannot be had, or whose filter would be past
    the limit above, has a Fallback and runs whole in wave one, as on today's line.
  .OUTPUTS
    preset -> { Cpu, Device (filters, '' for none), CpuNames, DeviceNames, Fallback ('' or why) }.
  #>
  param([Parameter(Mandatory)][System.Collections.IDictionary]$Builds, [System.Collections.IDictionary]$Filters = @{})
  $plan = [ordered]@{}
  foreach ($p in $Builds.Keys) {
    $re = if ($Filters.Contains($p) -and $Filters[$p]) { $Filters[$p] } else { '.' }
    $all = Get-CTestList -BuildDir $Builds[$p] -Regex $re
    $gpu = Get-CTestList -BuildDir $Builds[$p] -Regex $re -Extra @('-L', '^gpu$')
    $inv = Get-CTestList -BuildDir $Builds[$p] -Regex $re -Extra @('-L', '^config_invariant$')
    $why = @(@($all, $gpu, $inv) | Where-Object { $null -eq $_.Count } | ForEach-Object { $_.Why })
    # A list whose names are fewer than its count would leave a test out of both halves: never split.
    if (-not $why.Count) { $why = @(@($all, $gpu, $inv) | Where-Object { @($_.Names).Count -ne $_.Count } | ForEach-Object { "ctest counted $($_.Count) tests and named $(@($_.Names).Count)" }) }
    $entry = [ordered]@{ Cpu = ''; Device = ''; CpuNames = @(); DeviceNames = @(); Fallback = '' }
    if ($why.Count) { $entry.Fallback = "its tests could not be listed: $($why[0])" }
    else {
      $device = @($gpu.Names | Where-Object { $_ -notin @($inv.Names) })
      $cpu = @($all.Names | Where-Object { $_ -notin $device })
      $entry.CpuNames = $cpu; $entry.DeviceNames = $device
      $entry.Cpu = ConvertTo-NameFilter $cpu; $entry.Device = ConvertTo-NameFilter $device
      $long = @($entry.Cpu, $entry.Device | Where-Object { $_.Length -gt $script:SplitFilterMost })
      if ($long.Count) { $entry.Fallback = "a half's filter is $($long[0].Length) characters, past the $($script:SplitFilterMost) one suite is given" }
      # No test in either half: the suite runs as on today's line, so its record says what its filter found.
      elseif (-not $cpu.Count -and -not $device.Count) { $entry.Fallback = 'its filter lists no test here' }
    }
    $plan[$p] = $entry
  }
  $plan
}

function ConvertTo-CommandLine {
  <#
  .SYNOPSIS
    One Windows command line from an argument list, each argument quoted the way CommandLineToArgvW
    reads it back (Start-Process joins its -ArgumentList with spaces and quotes nothing, so a path
    or a regex with a space or a quote would arrive as two arguments).
  #>
  param([string[]]$Arguments)
  $parts = foreach ($a in $Arguments) {
    if ($a -ne '' -and $a -notmatch '[\s"]') { $a; continue }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $slashes = 0
    foreach ($ch in $a.ToCharArray()) {
      if ($ch -eq '\') { $slashes++; continue }
      if ($ch -eq '"') { [void]$sb.Append('\', 2 * $slashes + 1); [void]$sb.Append('"'); $slashes = 0; continue }
      if ($slashes) { [void]$sb.Append('\', $slashes); $slashes = 0 }
      [void]$sb.Append($ch)
    }
    if ($slashes) { [void]$sb.Append('\', 2 * $slashes) }
    [void]$sb.Append('"')
    $sb.ToString()
  }
  $parts -join ' '
}

function Read-CTestLog {
  <#
  .SYNOPSIS
    Every test record of one kept LastTest.log: its name and what the record itself says.
  .DESCRIPTION
    Status is the record's footer, read with the test's own output beside it, because the footer
    alone lies once: CTest writes "Test Passed." for a test its console calls ***Skipped (exit 75,
    SKIP_RETURN_CODE: the test's processes gave up waiting for the GPU lock; 2026-11-21). So:
      passed      the footer says Passed and the output did not give up without a summary
      gave-up     the output says "gave up waiting for the GPU lock" and carries no doctest summary
      failed      the footer says Failed
      incomplete  no footer (the run was cut off inside the record)
    The footer has two spellings. A test CTest judges by its exit code ends "Test Passed." or
    "Test Failed."; one it judges by a regular expression (PASS_REGULAR_EXPRESSION, which the hosts'
    generators tests carry) ends "Test Pass Reason:" or "Test Fail Reason:" with the reason on the
    next line, and never the first form. Batch 73's first gate read the four generators tests of
    three suites as cut off for knowing only the first.
    NoCase is a doctest summary of zero test cases; Summary says whether a doctest summary is there.
  #>
  param([Parameter(Mandatory)][string]$Path)
  $raw = [IO.File]::ReadAllText($Path)
  $records = New-Object System.Collections.Generic.List[object]
  foreach ($blk in [regex]::Split($raw, '(?m)^(?=\d+/\d+ Testing: )')) {
    if ($blk -notmatch '^\d+/\d+ Testing: (\S+)') { continue }
    $name = $Matches[1]
    $summary = $blk -match '\[doctest\] test cases:'
    $gaveUp = $blk -match 'gave up waiting for the GPU lock'
    $noCase = $blk -match '\[doctest\] test cases:\s+0 \|'
    $status = if ($blk -match '(?m)^Test (Failed\.|Fail Reason:)') { 'failed' }
              elseif ($blk -match '(?m)^Test (Passed\.|Pass Reason:)') { if ($gaveUp -and -not $summary) { 'gave-up' } else { 'passed' } }
              else { 'incomplete' }
    $records.Add([pscustomobject]@{ Name = $name; Status = $status; GaveUp = $gaveUp; Summary = $summary; NoCase = $noCase; Log = $Path })
  }
  , $records.ToArray()
}

function Test-NoCaseByDesign {
  <#
  .SYNOPSIS
    The three records that run no doctest case by design: the NPC replay's cases need the ECS
    (minimal and no-ecs), and the frame loop's need the capabilities the minimal build switches off.
  #>
  param([string]$Name, [string]$Preset)
  ($Name -eq 'engine_cli.npc_replay' -and $Preset -in 'msvc-minimal', 'msvc-no-ecs') -or
    ($Name -eq 'engine_view.frame_loop' -and $Preset -eq 'msvc-minimal')
}

function Get-SuiteState {
  <#
  .SYNOPSIS
    A suite's tests by name, each at its last record across the suite's kept logs in the order they
    were written (a rerun's log after the pass it reruns), with what is wrong with the suite.
  .OUTPUTS
    Tests (name -> last record), Failed, GaveUp, Incomplete (names), Records (count).
  #>
  param([string[]]$Logs = @())
  $last = [ordered]@{}
  $count = 0
  foreach ($log in $Logs) {
    foreach ($r in (Read-CTestLog -Path $log)) { $last[$r.Name] = $r; $count++ }
  }
  $by = { param($s) @($last.Values | Where-Object { $_.Status -eq $s } | ForEach-Object { $_.Name }) }
  [pscustomobject]@{
    Tests = $last; Records = $count
    # @() again: a scriptblock's one-element array reaches its caller as the element itself.
    Failed = @(& $by 'failed'); GaveUp = @(& $by 'gave-up'); Incomplete = @(& $by 'incomplete')
  }
}

function Get-RerunPlan {
  <#
  .SYNOPSIS
    What a suite earns a second look at, once, alone: every test that gave up waiting for the card,
    and engine_editor when it is the suite's only failure (its end-to-end cases depend on which
    window the desktop has in front; beside other suites' windows they failed and alone they passed,
    A40). Nothing else is rerun: a failure is a verdict.
  #>
  param([Parameter(Mandatory)]$State)
  $names = @($State.GaveUp)
  if (@($State.Failed).Count -eq 1 -and $State.Failed[0] -eq 'engine_editor' -and @($State.Incomplete).Count -eq 0) { $names += 'engine_editor' }
  $names
}

function Test-RunExplained {
  <#
  .SYNOPSIS
    Whether one `tools/dev.ps1 test` run's exit code is what its own kept logs say: 0 is; 75 only when
    a log of that run holds a record that gave up waiting for the card (its give-ups are then judged
    by the suite's state); anything else only when a log of that run holds a failed or cut-off record.
    A run that exited 1 having kept nothing, 8 over all-passed records, or 75 over records none of
    which gave up, is a fault even when a later rerun passed: the code and the log disagree. dev.ps1
    exits 75 for any "(Skipped)" line, and a skipped record whose give-up line is missing reads as
    passed (Read-CTestLog), so a 75 taken on trust would be a test that never ran read as a pass
    (T217-M3).
  #>
  param([int]$Exit, [string[]]$Logs = @())
  if ($Exit -eq 0) { return $true }
  $own = Get-SuiteState -Logs $Logs
  if ($Exit -eq 75) { return [bool]@($own.GaveUp).Count }
  [bool](@($own.Failed).Count + @($own.Incomplete).Count)
}

function Read-LegVerdict {
  <#
  .SYNOPSIS
    The gate's reading of the Linux leg's verdict file at the end: no verdict when the file is
    missing, unreadable, not finished (`done`: a leg that died part-way never writes it), or names
    other than -Expected containers; otherwise a line per container and the red ones by name.
  #>
  param([Parameter(Mandatory)][string]$Path, [int]$Expected = 3)
  $v = $null
  if (Test-Path -LiteralPath $Path) { try { $v = Get-Content -LiteralPath $Path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop } catch { $v = $null } }
  $lines = New-Object System.Collections.Generic.List[string]
  $reds = New-Object System.Collections.Generic.List[string]
  $none = $null
  $done = $v -and $v.PSObject.Properties['done'] -and $v.done -and $v.PSObject.Properties['presets']
  if (-not $done) { $none = 'the linux leg did not finish its verdict file' }
  else {
    $presets = @($v.presets.PSObject.Properties)
    foreach ($p in $presets) {
      $lines.Add("LINUX $($p.Name) exit $($p.Value.exit): $($p.Value.line)")
      if (-not $p.Value.ok) { $reds.Add("linux $($p.Name)") }
    }
    if ($presets.Count -ne $Expected) { $none = "the linux leg reported $($presets.Count) containers, not $Expected" }
  }
  [pscustomobject]@{ Verdict = $v; Lines = $lines.ToArray(); Red = $reds.ToArray(); NoVerdict = $none }
}

function Get-WorktreeDirt {
  <#
  .SYNOPSIS
    What makes a worktree other than the commit at its HEAD: every line of `git status --porcelain`
    (tracked changes and unmerged paths, and with -TrackedOnly not given, untracked files git does
    not ignore) and an unfinished merge, cherry-pick or revert. A gate's verdict names a commit, so
    its tree must be exactly that commit (T217-H1). A git that fails is a fault, never a clean tree.
  #>
  param([Parameter(Mandatory)][string]$Root, [switch]$TrackedOnly)
  $mode = if ($TrackedOnly) { 'no' } else { 'normal' }
  $st = @(& git -C $Root status --porcelain "--untracked-files=$mode" 2>$null)
  if ($LASTEXITCODE -ne 0) { throw "git status failed in $Root (exit $LASTEXITCODE)" }
  $dirt = @($st | ForEach-Object { "$_" } | Where-Object { $_ })
  foreach ($ref in 'MERGE_HEAD', 'CHERRY_PICK_HEAD', 'REVERT_HEAD') {
    $null = & git -C $Root rev-parse -q --verify $ref 2>$null
    if ($LASTEXITCODE -eq 0) { $dirt += "$ref exists: an unfinished operation" }
  }
  # Unrolled, one line an object: callers collect it with @(), and `, $dirt` would reach them as
  # one element holding the list.
  $dirt
}

function Get-IntegrityFindings {
  <#
  .SYNOPSIS
    Every kept log, record by record: CTest's word against the test's own.
  .DESCRIPTION
    Logs is a list of @{ Preset; Path } in the order they were written. Findings, each a line:
      GAVE-UP   a record that gave up with no summary, and no later record of the same test in the
                same preset has a verdict of its own (a doctest summary; for a test that never prints
                one, a footer without the give-up line)
      NO-CASE   a doctest summary of zero cases, except the three by design (Test-NoCaseByDesign),
                which are listed as "(by design)" and are not faults
      INCOMPLETE a record with no footer
  #>
  param([object[]]$Logs = @())
  $all = New-Object System.Collections.Generic.List[object]
  foreach ($l in $Logs) {
    foreach ($r in (Read-CTestLog -Path $l.Path)) { $all.Add([pscustomobject]@{ Preset = $l.Preset; Record = $r; File = (Split-Path $l.Path -Leaf) }) }
  }
  $lines = New-Object System.Collections.Generic.List[string]
  $bad = 0
  for ($i = 0; $i -lt $all.Count; $i++) {
    $e = $all[$i]; $r = $e.Record
    if ($r.GaveUp -and -not $r.Summary) {
      $resolved = $false
      for ($j = $i + 1; $j -lt $all.Count; $j++) {
        $later = $all[$j]
        if ($later.Preset -ne $e.Preset -or $later.Record.Name -ne $r.Name) { continue }
        if ($later.Record.Summary -or ($later.Record.Status -in 'passed', 'failed' -and -not $later.Record.GaveUp)) { $resolved = $true; break }
      }
      if ($resolved) { $lines.Add("GAVE-UP (answered later) $($e.File) $($r.Name)") }
      else { $lines.Add("GAVE-UP $($e.File) $($r.Name): no later record has a verdict of its own"); $bad++ }
    }
    if ($r.NoCase) {
      if (Test-NoCaseByDesign -Name $r.Name -Preset $e.Preset) { $lines.Add("NO-CASE (by design) $($e.File) $($r.Name)") }
      else { $lines.Add("NO-CASE $($e.File) $($r.Name)"); $bad++ }
    }
    if ($r.Status -eq 'incomplete') { $lines.Add("INCOMPLETE $($e.File) $($r.Name)"); $bad++ }
  }
  [pscustomobject]@{ Records = $all.Count; Faults = $bad; Lines = $lines.ToArray() }
}

function Read-ContainerVerdict {
  <#
  .SYNOPSIS
    One Linux container's verdict from its whole transcript and its exit code: green only when the
    script exited 0 and CTest's own summary line says no test failed out of more than none.
  #>
  param([string]$Text = '', [int]$Exit)
  $m = [regex]::Match("$Text", '(?m)\b(\d+)% tests passed, (\d+) tests? failed out of (\d+)')
  if (-not $m.Success) { return [pscustomobject]@{ Ok = $false; Line = 'no CTest summary in the transcript'; Exit = $Exit } }
  $ok = ($Exit -eq 0) -and ([int]$m.Groups[2].Value -eq 0) -and ([int]$m.Groups[3].Value -gt 0)
  [pscustomobject]@{ Ok = $ok; Line = $m.Value; Exit = $Exit }
}

function Get-TreeLitter {
  <#
  .SYNOPSIS
    What appeared in a worktree that nothing should have written: a new entry at its root other than
    the build and derived-data directories, or a new untracked file anywhere that git does not ignore.
    Sunday 2026-11-22's gate left a file named `$null` at the gate worktree's root; this names one.
  #>
  param([Parameter(Mandatory)][string]$Root, [string[]]$Before = @(), [string[]]$Allowed = @('build', 'ddc'))
  $now = Get-TreeEntries -Root $Root
  , @($now | Where-Object { $_ -notin $Before -and ($_ -split '/')[0] -notin $Allowed })
}

function Get-TreeEntries {
  # The root's own entries, and every untracked path git reports (not the ignored ones). A git that
  # fails throws: an empty list from a failed status would blind the litter check (T217-L7; a
  # module's functions run under the session's $ErrorActionPreference, not gate.ps1's Stop).
  param([Parameter(Mandatory)][string]$Root)
  $names = @(Get-ChildItem -LiteralPath $Root -Force | ForEach-Object { $_.Name })
  $st = @(& git -C $Root status --porcelain --untracked-files=all 2>$null)
  if ($LASTEXITCODE -ne 0) { throw "Get-TreeEntries: git status failed in $Root (exit $LASTEXITCODE); the litter check cannot see the tree" }
  $untracked = @($st | Where-Object { $_ -like '?? *' } | ForEach-Object { $_.Substring(3).Trim('"') })
  , @(@($names) + @($untracked) | Sort-Object -Unique)
}

# The steps a verdict holds a state for (T220), each 'green', 'red', 'inconclusive', 'skipped' (by
# the caller's -Skip) or 'not run' (not earned: the suites were not green). The core steps are what
# a follow-up can never run again and must find green; the earned ones are what it completes.
$script:CoreSteps = @('checks', 'builds', 'suites', 'integrity', 'tree')
$script:EarnedSteps = @('listeners', 'budgets', 'weaker-card', 'linux')

function Get-GateSteps { [pscustomobject]@{ Core = $script:CoreSteps; Earned = $script:EarnedSteps } }

function Get-BudgetStepState {
  <#
  .SYNOPSIS
    The frame budgets' step from tools/frame-budget.ps1's exit codes (T220): green, red or
    inconclusive, never a pass read from a retry of a failure.
  .DESCRIPTION
    First is the whole flight's exit; Busy the runs its report.json holds as over on a busy machine;
    Again the exit of those runs flown once more by themselves (-Run), or $null when they were not.
      0                     green
      1, 3, 5, anything else red: over on a quiet machine, a failed run, not the budget's machine, a
                            summary that is not a native measurement. No second flight changes it.
      4  (only busy overs)  the busy runs are flown again alone: 0 green, 4 or 6 inconclusive, else red.
                            A 4 whose report names no busy run is red: the code and the report disagree.
      6  (compared with nothing: no budget for the session state) inconclusive; when it also had busy
                            runs they are flown again, and a 1 there is red.
  #>
  param([Parameter(Mandatory)][int]$First, [string[]]$Busy = @(), $Again = $null)
  if ($First -eq 0) { return 'green' }
  if ($First -notin 4, 6) { return 'red' }
  if ($First -eq 4 -and @($Busy).Count -eq 0) { return 'red' }
  if ($null -eq $Again) { return 'inconclusive' }
  $again = [int]$Again
  if ($again -eq 0) { return $(if ($First -eq 4) { 'green' } else { 'inconclusive' }) }
  if ($again -in 4, 6) { return 'inconclusive' }
  'red'
}

function Read-BudgetBusyRuns {
  <#
  .SYNOPSIS
    The ids of the runs a frame-budget report.json holds as over on a busy machine (Verdict 'busy'),
    or none when the report is missing or unreadable.
  #>
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path)) { return @() }
  try { $r = Get-Content -LiteralPath $Path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop } catch { return @() }
  @(@($r) | Where-Object { $_ -and $_.PSObject.Properties['Verdict'] -and $_.Verdict -eq 'busy' } | ForEach-Object { "$($_.Id)" })
}

function Read-BudgetPairedRuns {
  <#
  .SYNOPSIS
    The ids of the runs a frame-budget report.json holds with -Verdict (default 'paired', T253: over
    only on a busy machine and within the floor of the previous binary flown beside them; 'pair-over'
    for the runs a steady pair found dearer).
  #>
  param([Parameter(Mandatory)][string]$Path, [string]$Verdict = 'paired')
  if (-not (Test-Path -LiteralPath $Path)) { return @() }
  try { $r = Get-Content -LiteralPath $Path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop } catch { return @() }
  @(@($r) | Where-Object { $_ -and $_.PSObject.Properties['Verdict'] -and $_.Verdict -eq $Verdict } | ForEach-Object { "$($_.Id)" })
}

function Read-BudgetPairLines {
  <#
  .SYNOPSIS
    Every side-by-side row a frame-budget report.json holds (T253), one object a row: run, line,
    statistic, the difference tip - previous, the floor (null for a statistic a pair never holds: a
    CPU median, any p99) and its state. The gate writes them to its verdict as information for whoever
    decides an inconclusive run; they decide nothing there.
  #>
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path)) { return @() }
  try { $r = Get-Content -LiteralPath $Path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop } catch { return @() }
  @(foreach ($run in @($r)) {
      if (-not $run -or -not $run.PSObject.Properties['Pair'] -or $null -eq $run.Pair) { continue }
      foreach ($p in @($run.Pair.Rows)) {
        if ($null -eq $p) { continue }
        [ordered]@{ run = "$($run.Id)"; line = "$($p.Line)"; stat = "$($p.Stat)"; difference_ms = $p.Difference; floor_ms = $p.Floor; state = "$($p.State)" }
      }
    })
}

function Get-BudgetRedWhy {
  <#
  .SYNOPSIS
    Why a red flight's verdict is no verdict of its bytes, or '' when it is one (T252, M1): only a
    quiet over is. frame-budget.ps1's exit 1 also covers a run that failed (engine-view exited
    non-zero, a prepare failed, no output) and a malformed one, and a missing or torn report.json is
    a flight that threw; a re-gate of the same bytes flies those again rather than inherit the red.
  #>
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path)) { return "red with no report ($Path)" }
  try { $r = Get-Content -LiteralPath $Path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop } catch { return "red with a report that could not be read ($Path)" }
  $notPass = @(@($r) | Where-Object { $_ } | ForEach-Object { [pscustomobject]@{ Id = "$($_.Id)"; Verdict = $(if ($_.PSObject.Properties['Verdict']) { "$($_.Verdict)" } else { '' }) } } |
      Where-Object { $_.Verdict -notin 'pass', 'paired' })
  $unmeasured = @($notPass | Where-Object { $_.Verdict -notin 'over', 'pair-over' })
  if ($unmeasured.Count) { return "red by a run that did not measure: $(@($unmeasured | ForEach-Object { "$($_.Id) $($_.Verdict)" }) -join ', ')" }
  # A pair's red (T253, 'pair-over') is a verdict of the tip against one kept binary, and is carried as
  # a quiet over is: the gate records that binary's SHA-256 beside it (budgets.red_by_pair), and
  # Find-BudgetCarry passes it over only for a gate that pairs against another binary.
  if (-not $notPass.Count) { return 'red with no run over in its report' }
  ''
}

function Get-BinaryDigest {
  <#
  .SYNOPSIS
    A binary's SHA-256 as the budgets' digest reads it (T258): read past the build stamp and the
    fields the linker derives from the whole image, so that a commit which changes only a page, a
    test or a script keeps an app's digest, and a commit that changes one engine source does not.
  .DESCRIPTION
    A file that is no PE image (an ELF, a stand-in, a library someone else built) is its plain
    SHA-256, Form 'bytes'. A PE image is hashed with these bytes zeroed, and nothing else, Form
    'pe-past-stamp': the COFF header's time stamp and the optional header's checksum; each debug
    directory entry's time stamp, a CodeView record's GUID and age (the PDB signature), and a
    reproducible link's 32-byte hash (/Brepro writes the time stamp, the signature and that hash
    from a hash of the image, so a moved stamp moves all three); the export and resource
    directories' time stamps; and the 48 bytes of the `.stamp` section (cmake/WriteBuildStamp.cmake:
    a dirty byte, then the commit). Code, data, imports, the PDB's path, the stamp section's padding
    and every other section are hashed as they are. Every run is found through the image's own
    tables and checked to lie inside the file, and a record reached through an RVA inside the
    section that backs it; a record that does not check is hashed as it is. **An image whose stamp
    is not one `.stamp` section of exactly 48 bytes**, or whose headers do not hold their own
    tables, is hashed as it is (Form 'bytes'): a skipped run never grows past the bytes the build
    stamp writes. Stamp is what the `.stamp` section says ('<commit>' or '<commit> dirty'), or ''
    when it has none, so a verdict still names the commit each binary it flew was built from.
  #>
  param([Parameter(Mandatory)][string]$Path)
  $bytes = [IO.File]::ReadAllBytes($Path)
  $form = 'bytes'
  $stamp = ''
  $u16 = { param($o) [int][BitConverter]::ToUInt16($bytes, $o) }
  $u32 = { param($o) [long][BitConverter]::ToUInt32($bytes, $o) }
  # The runs to zero, each [offset, length], found before any is zeroed and applied only when the
  # image as a whole checked (the stamp's section below).
  $runs = New-Object System.Collections.Generic.List[long[]]
  $run = { param([long]$o, [long]$n) if ($o -ge 0 -and $n -gt 0 -and $o + $n -le $bytes.Length) { $runs.Add([long[]]@($o, $n)) } }
  $pe = if ($bytes.Length -ge 64 -and $bytes[0] -eq 0x4D -and $bytes[1] -eq 0x5A) { & $u32 0x3C } else { -1 }
  if ($pe -gt 0 -and $pe + 26 -le $bytes.Length -and $bytes[$pe] -eq 0x50 -and $bytes[$pe + 1] -eq 0x45 -and $bytes[$pe + 2] -eq 0 -and $bytes[$pe + 3] -eq 0) {
    $sectionCount = & $u16 ($pe + 6)
    $optSize = & $u16 ($pe + 20)
    $opt = $pe + 24
    $magic = & $u16 $opt
    $dirs = switch ($magic) { 0x10b { $opt + 96 } 0x20b { $opt + 112 } default { -1 } }
    $table = $opt + $optSize
    $dirCount = if ($dirs -gt 0 -and $dirs -le $table -and $table -le $bytes.Length) { & $u32 ($dirs - 4) } else { -1 }
    # The directories inside the optional header, the section table inside the file.
    if ($dirCount -ge 0 -and $dirs + 8 * [Math]::Min($dirCount, 16) -le $table -and $table + 40 * $sectionCount -le $bytes.Length) {
      $sections = @(for ($i = 0; $i -lt $sectionCount; $i++) {
          $s = $table + 40 * $i
          [pscustomobject]@{ Name = [Text.Encoding]::ASCII.GetString($bytes, $s, 8).TrimEnd([char]0)
                             Va = (& $u32 ($s + 12)); VSize = (& $u32 ($s + 8)); RawSize = (& $u32 ($s + 16)); Raw = (& $u32 ($s + 20)) } })
      # The file offset of an RVA whose $n bytes lie inside one section's file-backed content, or -1.
      $offsetOf = { param([long]$rva, [long]$n)
        foreach ($s in $sections) {
          $backed = if ($s.VSize -gt 0) { [Math]::Min($s.VSize, $s.RawSize) } else { $s.RawSize }
          if ($rva -ge $s.Va -and $rva + $n -le $s.Va + $backed -and $s.Raw + $backed -le $bytes.Length) { return $s.Raw + ($rva - $s.Va) }
        }
        -1 }
      $dir = { param($i) if ($i -lt [Math]::Min($dirCount, 16)) { [pscustomobject]@{ Rva = (& $u32 ($dirs + 8 * $i)); Size = (& $u32 ($dirs + 8 * $i + 4)) } } else { $null } }
      $stampSections = @($sections | Where-Object { $_.Name -eq '.stamp' })
      $stampOk = $stampSections.Count -eq 0
      if ($stampSections.Count -eq 1) {
        $ss = $stampSections[0]
        if ($ss.VSize -eq 48 -and $ss.RawSize -ge 48 -and $ss.Raw -gt 0 -and $ss.Raw + 48 -le $bytes.Length) {
          $stampOk = $true
          $end = [Array]::IndexOf($bytes, [byte]0, [int]($ss.Raw + 1), 47)
          if ($end -gt $ss.Raw + 1) {
            $stamp = [Text.Encoding]::ASCII.GetString($bytes, [int]($ss.Raw + 1), [int]($end - $ss.Raw - 1))
            if ($bytes[$ss.Raw] -eq [byte][char]'1') { $stamp += ' dirty' }
          }
          & $run $ss.Raw 48
        }
      }
      if ($stampOk) {
        $form = 'pe-past-stamp'
        & $run ($pe + 8) 4
        & $run ($opt + 64) 4
        $debug = & $dir 6
        if ($debug -and $debug.Size -ge 28) {
          $at = & $offsetOf $debug.Rva ([Math]::Floor($debug.Size / 28) * 28)
          for ($e = 0; $at -ge 0 -and $e -lt [Math]::Floor($debug.Size / 28); $e++) {
            $entry = $at + 28 * $e
            & $run ($entry + 4) 4
            $type = & $u32 ($entry + 12); $size = & $u32 ($entry + 16); $rva = & $u32 ($entry + 20); $raw = & $u32 ($entry + 24)
            # A record is read only where its RVA and its file offset name the same bytes.
            if ($size -lt 4 -or (& $offsetOf $rva $size) -ne $raw) { continue }
            # CodeView (2): 'RSDS', the GUID and the age; the PDB's path after them stays.
            if ($type -eq 2 -and $size -ge 24 -and [Text.Encoding]::ASCII.GetString($bytes, [int]$raw, 4) -eq 'RSDS') { & $run ($raw + 4) 20 }
            # The reproducible link's record (16): a length of 32, then the hash; the length stays.
            if ($type -eq 16 -and $size -eq 36 -and (& $u32 $raw) -eq 32) { & $run ($raw + 4) 32 }
          }
        }
        foreach ($i in 0, 2) {
          $d = & $dir $i
          if ($d -and $d.Size -ge 8) { $at = & $offsetOf $d.Rva 8; if ($at -ge 0) { & $run ($at + 4) 4 } }
        }
        foreach ($r in $runs) { [Array]::Clear($bytes, [int]$r[0], [int]$r[1]) }
      } else { $stamp = '' }
    }
  }
  $sha = [Security.Cryptography.SHA256]::Create()
  try { $hash = -join ($sha.ComputeHash($bytes) | ForEach-Object { $_.ToString('x2') }) } finally { $sha.Dispose() }
  [pscustomobject]@{ Sha256 = $hash; Form = $form; Stamp = $stamp }
}

function Get-BudgetInputs {
  <#
  .SYNOPSIS
    The bytes a frame-budget flight is a function of (T252; docs/ci/gate.md, "The budgets first, and carried by
    their bytes"), each as a SHA-256 and one digest over them all.
  .DESCRIPTION
    The release engine-view and every library beside it, each read past its build stamp
    (Get-BinaryDigest, T258: a commit that changes no engine source keeps its digest), with the
    commit each stamp names in Stamps, outside the digest; the budget file less its `occupancy` list
    (the occupancy step's, which decides nothing; T260); the judge
    (tools/frame-budget.ps1 and the modules it imports that shape a verdict, tools/lib/FrameBudget.psm1 and
    tools/lib/BoardPower.psm1); each run's scene and camera path, and
    every file a scene names, followed through the JSON and glTF files it reaches (a string that
    resolves to a file from the naming file's folder is a file it names); a run's `prepare` tool;
    and the adapter and its driver as nvidia-smi names them. Keys are the files' paths under Root
    with forward slashes, so a worktree's own path is in no key, and a release app names its PDB
    by file name (T315), so the PDB's record does not name the worktree either (an included
    header's __FILE__ still can: docs/ci/gate.md, "What the bytes are in practice"). Carryable
    is false, with Why, when engine-view or the budget file is missing or the file cannot be read:
    a digest over a missing binary carries nothing.
  #>
  param([Parameter(Mandatory)][string]$Root, [string]$Preset = 'msvc-release')
  $Root = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
  $files = [ordered]@{}
  $why = New-Object System.Collections.Generic.List[string]
  $seen = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
  $keyOf = { param($p)
    $full = [IO.Path]::GetFullPath($p)
    if ($full.StartsWith($Root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { $full.Substring($Root.Length + 1).Replace('\', '/') } else { $full }
  }
  $add = { param($p)
    $full = [IO.Path]::GetFullPath($p)
    if (-not $seen.Add($full)) { return $false }
    $files[(& $keyOf $full)] = if (Test-Path -LiteralPath $full -PathType Leaf) { (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash.ToLowerInvariant() } else { 'missing' }
    $true
  }
  # A binary the build made (engine-view, a library beside it, a run's prepare tool) is keyed past
  # its build stamp (Get-BinaryDigest, T258), and the commit its stamp names is kept beside the
  # digest, outside it.
  $stamps = [ordered]@{}
  $addBinary = { param($p)
    $full = [IO.Path]::GetFullPath($p)
    if (-not $seen.Add($full)) { return }
    $key = & $keyOf $full
    if (-not (Test-Path -LiteralPath $full -PathType Leaf)) { $files[$key] = 'missing'; return }
    $d = Get-BinaryDigest -Path $full
    $files[$key] = $d.Sha256
    if ($d.Stamp) { $stamps[$key] = $d.Stamp }
  }
  # A scene, a path or a glTF file, and every file its strings name, breadth first.
  $follow = { param($start)
    $queue = New-Object System.Collections.Generic.Queue[string]
    if (& $add $start) { $queue.Enqueue([IO.Path]::GetFullPath($start)) }
    while ($queue.Count) {
      $f = $queue.Dequeue()
      if ($f -notmatch '\.(json|gltf)$' -or -not (Test-Path -LiteralPath $f -PathType Leaf)) { continue }
      $dir = Split-Path -Parent $f
      $text = [IO.File]::ReadAllText($f)
      foreach ($m in [regex]::Matches($text, '"((?:[^"\\\r\n]|\\.){1,400})"')) {
        $v = $m.Groups[1].Value -replace '\\/', '/' -replace '\\\\', '\'
        if ($v -like 'data:*' -or $v.IndexOfAny([IO.Path]::GetInvalidPathChars()) -ge 0 -or $v -notmatch '\.[A-Za-z0-9]+$') { continue }
        try { $cand = [IO.Path]::GetFullPath([IO.Path]::Combine($dir, $v)) } catch { continue }
        if ((Test-Path -LiteralPath $cand -PathType Leaf) -and (& $add $cand)) { $queue.Enqueue($cand) }
      }
    }
  }
  try {
    $exe = if ($IsWindows) { '.exe' } else { '' }
    $bin = Join-Path $Root "build/$Preset/bin"
    $view = Join-Path $bin "engine-view$exe"
    & $addBinary $view
    if (-not (Test-Path -LiteralPath $view -PathType Leaf)) { $why.Add("no release engine-view at $view") }
    if (Test-Path -LiteralPath $bin) {
      foreach ($l in @(Get-ChildItem -LiteralPath $bin -File | Where-Object { $_.Extension -in '.dll', '.so' } | Sort-Object Name)) { & $addBinary $l.FullName }
    }
    foreach ($judge in 'tools/frame-budget.ps1', 'tools/lib/FrameBudget.psm1', 'tools/lib/BoardPower.psm1') { [void](& $add (Join-Path $Root $judge)) }
    $budget = Join-Path $Root 'content/budgets/frame-budgets.json'
    if (-not (Test-Path -LiteralPath $budget -PathType Leaf)) { [void](& $add $budget); $why.Add("no budget file at $budget") }
    else {
      $plan = Get-Content -LiteralPath $budget -Raw | ConvertFrom-Json
      # The budget file is keyed by what the judge reads of it: its text with the `occupancy` list
      # taken out, as compact JSON. That list is the occupancy step's (T260), which decides nothing,
      # so editing it never voids a carried budget; editing a run, a budget or a tolerance still does.
      $judged = $plan | Select-Object -Property * -ExcludeProperty occupancy
      $sha = [Security.Cryptography.SHA256]::Create()
      try { $files[(& $keyOf $budget)] = -join ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes(($judged | ConvertTo-Json -Depth 64 -Compress))) | ForEach-Object { $_.ToString('x2') }) }
      finally { $sha.Dispose() }
      [void]$seen.Add([IO.Path]::GetFullPath($budget))
      foreach ($r in @($plan.runs)) {
        foreach ($n in 'scene', 'path') { if ($r.PSObject.Properties[$n] -and $r.$n) { & $follow (Join-Path $Root "$($r.$n)") } }
        if ($r.PSObject.Properties['prepare'] -and $r.prepare) { & $addBinary (Join-Path $bin ("$(@($r.prepare)[0])" + $exe)) }
      }
    }
  } catch { $why.Add("the inputs could not be read: $($_.Exception.Message)") }
  $device = ''
  $smi = Get-Command nvidia-smi -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($smi) { $device = (@(& $smi.Source --query-gpu=name,driver_version --format=csv,noheader 2>$null) -join '; ').Trim() }
  # The session's state selects the budget rows the judge holds a run to (a locked session is a
  # slower card; docs/subsystems/bench.md), so it is a byte of the flight like the adapter (S4). A
  # lock screen is a LogonUI process, as foundation/bench reads it.
  if ($IsWindows) { $device += "; session $(if (Get-Process -Name LogonUI -ErrorAction SilentlyContinue) { 'locked' } else { 'unlocked' })" }
  $lines = @($files.Keys | Sort-Object -CaseSensitive | ForEach-Object { "file $_ $($files[$_])" }) + "device $device"
  $sha = [Security.Cryptography.SHA256]::Create()
  try { $digest = -join ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($lines -join "`n")) | ForEach-Object { $_.ToString('x2') }) } finally { $sha.Dispose() }
  [ordered]@{ digest = $digest; carryable = ($why.Count -eq 0); why = @($why); device = $device; files = $files; stamps = $stamps }
}

function Find-BudgetCarry {
  <#
  .SYNOPSIS
    The newest earlier verdict whose budgets were decided (green or red) over the same bytes (T252),
    or $null. Paths are verdict files; one unreadable, undecided, flown over inputs that changed
    while it flew, or of another digest is passed over. A red is carried as surely as a green: a
    quiet over is a verdict of those bytes, and flying them again would retry a check into passing.
    So when decided verdicts of the digest disagree, the newest red stands over any green, older or
    newer (S3); the gate marks a red that is not a quiet over or a pair's not carryable (Get-BudgetRedWhy).
    A red that rests only on a pair (budgets.red_by_pair, T253) is keyed by the kept binary as well:
    it is passed over by a gate that pairs against a binary of another SHA-256 (-KeptSha), and carried
    by every other gate of the digest, one that pairs against nothing included.
  #>
  param([Parameter(Mandatory)][string]$Digest, [string[]]$Paths = @(), [string]$KeptSha = '')
  $best = $null
  foreach ($p in @($Paths | Where-Object { $_ } | Select-Object -Unique)) {
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
    try { $v = Get-Content -LiteralPath $p -Raw | ConvertFrom-Json } catch { continue }
    $b = if ($v -and $v.PSObject.Properties['budgets']) { $v.budgets } else { $null }
    if (-not $b -or -not $b.PSObject.Properties['inputs'] -or -not $b.inputs) { continue }
    try { if ("$($b.inputs.digest)" -ne $Digest -or -not $b.inputs.carryable -or "$($b.state)" -notin 'green', 'red') { continue } } catch { continue }
    $ended = if ($v.PSObject.Properties['ended']) { "$($v.ended)" } else { '' }
    $isRed = "$($b.state)" -eq 'red'
    if ($isRed -and $KeptSha -and $b.PSObject.Properties['red_by_pair'] -and $b.red_by_pair -and
        "$($b.red_by_pair.engine_view_sha256)".ToLowerInvariant() -ne $KeptSha.ToLowerInvariant()) { continue }
    if ($best -and ($best.Red -and -not $isRed)) { continue }
    if ($best -and ($best.Red -eq $isRed) -and $ended -le $best.Ended) { continue }
    $best = [pscustomobject]@{ Path = $p; Verdict = $v; Ended = $ended; Red = $isRed }
  }
  if (-not $best) { return $null }
  $v = $best.Verdict
  # Where the flight it rests on was made: the earlier verdict's own sources when it records them
  # (it may itself have carried), else that verdict.
  $get = { param($n) if ($v.PSObject.Properties[$n]) { "$($v.$n)" } else { '' } }
  $sources = @([ordered]@{ verdict = $best.Path; batch = (& $get 'batch'); started = (& $get 'started'); ended = (& $get 'ended') })
  if ($v.PSObject.Properties['sources'] -and $v.sources -and $v.sources.PSObject.Properties['budgets']) {
    # Its own entry names the file by the name it was written under, which a re-gate of the same
    # -Batch has since set aside and is about to write again: name the file as it is found (S2).
    $sources = @($v.sources.budgets | ForEach-Object {
        if ($_ -and $_.PSObject.Properties['batch'] -and "$($_.batch)" -eq (& $get 'batch') -and $_.PSObject.Properties['started'] -and "$($_.started)" -eq (& $get 'started')) { $_.verdict = $best.Path }
        $_ })
  }
  [pscustomobject]@{ Path = $best.Path; Batch = (& $get 'batch'); State = "$($v.budgets.state)"; Budgets = $v.budgets
                     Step = $(if ($v.PSObject.Properties['steps'] -and $v.steps.PSObject.Properties['budgets']) { $v.steps.budgets } else { $null }); Sources = $sources }
}

function Get-FoldPlan {
  <#
  .SYNOPSIS
    Whether an earlier verdict can be completed by a follow-up at this tip, and which steps the
    follow-up runs (T220; docs/ci/gate.md, "A follow-up that completes a verdict").
  .DESCRIPTION
    Refusal is a sentence when it cannot: a verdict that records no step states, one for another
    commit, one whose tree changed or gained litter while it ran, one that holds any step red or whose
    own red or no_verdict list is not empty (a red step is a verdict: no follow-up turns it green), or one whose core steps (checks, builds, suites,
    integrity, tree) are not all green. Otherwise Run is every earned step (listeners, budgets,
    weaker-card, linux) it holds inconclusive, not run or skipped, less those this run -Skips, and
    a plan with nothing to run is refused too. Sources is the earlier verdict's own per-step sources
    when it was itself folded, else every step it holds named to it.
  #>
  param([Parameter(Mandatory)]$Earlier, [Parameter(Mandatory)][string]$EarlierPath, [Parameter(Mandatory)][string]$Tip, [string[]]$Skip = @())
  $no = { param($why) [pscustomobject]@{ Refusal = $why; Run = @(); States = $null; Sources = $null } }
  $has = { param($o, $n) $o -and $o.PSObject.Properties[$n] }
  if (-not (& $has $Earlier 'states') -or -not $Earlier.states) { return & $no "$EarlierPath records no step states (a verdict from before T220), so there is nothing to fold it with" }
  if ("$($Earlier.tip)" -ne $Tip) { return & $no "$EarlierPath is for $($Earlier.tip) and the tree is at ${Tip}: nothing folds across two HEADs" }
  $dirty = @(@($Earlier.tree_changed) + @($Earlier.litter) | Where-Object { $_ })
  if ($dirty) { return & $no "$EarlierPath ran on a tree that changed or gained litter ($($dirty -join '; ')): nothing folds across a dirty tree" }
  $states = [ordered]@{}
  foreach ($s in $script:CoreSteps + $script:EarnedSteps) {
    $states[$s] = if (& $has $Earlier.states $s) { "$($Earlier.states.$s)" } else { 'missing' }
  }
  $red = @($states.Keys | Where-Object { $states[$_] -eq 'red' })
  if ($red) { return & $no "$EarlierPath holds $($red -join ', ') red: a red step is a verdict, and no follow-up turns it green" }
  # Its own red and no-verdict lists are read as well as its states (T220-L2): every red today maps to
  # a state, but a red added later without one must still refuse the fold rather than slip past it.
  $ownRed = @(if (& $has $Earlier 'red') { @($Earlier.red) | Where-Object { $_ } })
  if ($ownRed) { return & $no "$EarlierPath is red ($($ownRed -join '; ')): a red verdict is a verdict, and no follow-up turns it green" }
  $noVerdict = @(if (& $has $Earlier 'no_verdict') { @($Earlier.no_verdict) | Where-Object { $_ } })
  if ($noVerdict) { return & $no "$EarlierPath holds no verdict for $($noVerdict -join ', '): a leg that left none is red, and no follow-up turns it green" }
  $core = @($script:CoreSteps | Where-Object { $states[$_] -ne 'green' })
  if ($core) { return & $no "$EarlierPath holds $(@($core | ForEach-Object { "$_ $($states[$_])" }) -join ', '): a follow-up runs no check, build or suite, so it completes only a verdict whose are green" }
  $run = @($script:EarnedSteps | Where-Object { $states[$_] -in 'inconclusive', 'not run', 'skipped', 'missing' -and $_ -notin $Skip })
  if (-not $run) { return & $no "$EarlierPath holds nothing this follow-up would run (its states: $(@($script:EarnedSteps | ForEach-Object { "$_ $($states[$_])" }) -join ', '))" }
  $sources = [ordered]@{}
  $own = @([ordered]@{ verdict = $EarlierPath; batch = "$($Earlier.batch)"; started = "$($Earlier.started)"; ended = "$($Earlier.ended)" })
  foreach ($s in $states.Keys) {
    # Assigned whole, never through an `if` expression, which would unroll a list of one.
    $sources[$s] = $own
    if ((& $has $Earlier 'sources') -and $Earlier.sources -and (& $has $Earlier.sources $s)) { $sources[$s] = @($Earlier.sources.$s) }
  }
  [pscustomobject]@{ Refusal = $null; Run = $run; States = $states; Sources = $sources }
}

function Get-OpenStepsText {
  <#
  .SYNOPSIS
    The steps of a verdict's states that are neither green nor skipped, grouped by state
    ("inconclusive: budgets; not run: listeners"), or '' when there are none (T220-L1): what an exit 4
    and after-gate's refusal name, so neither names nothing.
  #>
  param($States)
  if (-not $States) { return '' }
  $pairs = if ($States -is [System.Collections.IDictionary]) { @($States.Keys | ForEach-Object { , @("$_", "$($States[$_])") }) }
           else { @($States.PSObject.Properties | ForEach-Object { , @($_.Name, "$($_.Value)") }) }
  $by = [ordered]@{}
  foreach ($p in $pairs) {
    if ($p[1] -in 'green', 'skipped') { continue }
    if (-not $by.Contains($p[1])) { $by[$p[1]] = New-Object System.Collections.Generic.List[string] }
    $by[$p[1]].Add($p[0])
  }
  @($by.Keys | ForEach-Object { "${_}: $($by[$_] -join ', ')" }) -join '; '
}

# **The raw files of a capture do not outlive the step that made it** (T260; docs/ci/gate.md, "The
# card's occupancy by pass"). An Nsight Systems report and its export hold the whole environment of
# the process that captured, so `gpu-pass-metrics.ps1 gate` deletes them in a `finally` on every way
# out, and the gate sweeps its occupancy folder once more after the step and names anything the step
# left. The reduced tables (read.txt, occupancy.json), the frame records and the power file stay.
# `profile.jsonl` is the export (the frame records are `frames.jsonl`, kept).
$script:CaptureRawPatterns = @('*.nsys-rep', '*.qdrep', '*.qdstrm', '*.sqlite', '*.arrows', 'profile.jsonl')
function Get-CaptureRaw {
  param([Parameter(Mandatory)][string]$Dir)
  if (-not (Test-Path -LiteralPath $Dir)) { return @() }
  return @(Get-ChildItem -LiteralPath $Dir -Recurse -File -Force | Where-Object { $n = $_.Name; @($script:CaptureRawPatterns | Where-Object { $n -like $_ }).Count -gt 0 })
}
function Remove-CaptureRaw {
  # Deletes them and returns one { Name, Bytes, Left } a file: Left is the error when it could not be
  # deleted (a file still open), which the caller names.
  param([Parameter(Mandatory)][string]$Dir)
  foreach ($f in (Get-CaptureRaw -Dir $Dir)) {
    $left = ''
    try { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction Stop } catch { $left = $_.Exception.Message }
    [pscustomobject]@{ Name = $f.FullName.Substring($Dir.TrimEnd('\', '/').Length + 1); Bytes = [long]$f.Length; Left = $left }
  }
}

# The budgets' watts as a recorded column of the verdict (T259): each run's `BoardPower` block from a
# flight's report.json, by run id; absent runs and a missing report read as nothing. Decides nothing.
function Read-BudgetBoardPower {
  param([Parameter(Mandatory)][string]$Path)
  $map = [ordered]@{}
  if (-not (Test-Path -LiteralPath $Path)) { return $map }
  try { $report = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json } catch { return $map }
  foreach ($r in @($report)) {
    if ($null -eq $r -or -not $r.PSObject.Properties['Id']) { continue }
    $map[[string]$r.Id] = if ($r.PSObject.Properties['BoardPower']) { $r.BoardPower } else { $null }
  }
  return $map
}

# The occupancy step's console lines: one a flight, its state, and for a recorded one the zones of at
# least -MinMs a frame, largest first, as `zone ms (issue % / warps %)`. Culture-free (`F` formats
# under the invariant culture, no `P`): a line a test matches is one text on every machine.
function Format-OccupancyLines {
  param($Occupancy, [double]$MinMs = 0.1)
  $inv = [Globalization.CultureInfo]::InvariantCulture
  # A figure the table does not hold (null: the export had no such metric) prints n/a, never a 0
  # that would pass for a measurement.
  $fig = { param($v, [string]$f) if ($null -eq $v) { 'n/a' } else { [string]::Format($inv, $f, [double]$v) } }
  foreach ($e in @($Occupancy.entries)) {
    if ($null -eq $e) { continue }
    $head = "OCCUPANCY $($e.id): $($e.state)"
    if ($e.state -ne 'recorded') { "$head$(if ($e.why) { ": $($e.why)" })"; continue }
    $o = $e.occupancy
    $zones = @($o.zones | Where-Object { $null -ne $_.ms -and [double]$_.ms -ge $MinMs } | ForEach-Object {
        '{0} {1} ms ({2} issue / {3} warps)' -f $_.zone, (& $fig $_.ms '{0:F2}'), (& $fig $_.issue.p50 '{0:F0}%'), (& $fig $_.warps.p50 '{0:F0}%') })
    $tie = if ($o.tie_checked) { 'tie checked' } else { 'tie NOT checked' }
    # A flight that waited for a quiet machine says how long (T266); one quiet at its first look, nothing.
    $qw = if ($e.PSObject.Properties['quiet_wait'] -and $e.quiet_wait -and [int]$e.quiet_wait.looks -gt 1) { [string]::Format($inv, ' (after {0:F0} s and {1} looks for a quiet machine)', [double]$e.quiet_wait.seconds, [int]$e.quiet_wait.looks) } else { '' }
    # The limit per pass where the flight was judged (T262): its state, what was over, the falls named.
    $lim = ''
    if ($e.PSObject.Properties['limits'] -and $e.limits -and $e.limits.state -and $e.limits.state -ne 'none') {
      $l = $e.limits
      $lim = "; limits $(if ($l.state -eq 'red') { 'RED' } else { $l.state })"
      if (@($l.over).Count) { $lim += ": $(@($l.over) -join '; ')" }
      if (@($l.falls).Count) { $lim += "; named: $(@($l.falls) -join '; ')" }
      if (@($l.missing).Count) { $lim += "; no zone $(@($l.missing) -join ', ')" }
      # Red or inconclusive says the machine's state the flight's summary gave, which decided it (T276).
      if ($l.state -in 'red', 'inconclusive' -and $l.PSObject.Properties['quiet_why'] -and $l.quiet_why) { $lim += "; the machine: $($l.quiet_why)" }
    }
    '{0}{5}: {1} frames of {2} ms, {3}; {4}{6}' -f $head, $o.frames, (& $fig $o.frame_ms '{0:F2}'), $tie, ($zones -join ', '), $qw, $lim
    # An over flown again as a pair against the kept binary (T327): what the pair read, what the
    # column is after it, and each line over in both tip flights side by side.
    if ($e.PSObject.Properties['pair'] -and $e.pair) {
      $p = $e.pair
      "OCCUPANCY $($e.id) pair against $(if ($p.against) { $p.against } else { 'no kept binary' }): $($p.verdict), the column $($p.state) (the limit read $($p.state_before)); $($p.why)"
      foreach ($r in @($p.rows)) {
        $two = { param($v) (@($v) | ForEach-Object { & $fig $_ '{0:F3}' }) -join ', ' }
        "OCCUPANCY $($e.id) pair: $($r.Line) $($r.Stat) previous $(& $two $r.Previous); tip $(& $two $r.Tip); tip - previous $(& $fig $r.Difference '{0:F3}'), floor $(& $fig $r.Floor '{0:F3}'): $($r.State)"
      }
    }
  }
}

# **The occupancy's chains of pairs ride in the budgets' map** (T327; docs/ci/gate-occupancy.md, "An over
# judged by a pair"): as `occupancy:<id>` in `budgets.pair_chains`, so tools/after-gate.ps1 keeps them in
# kept.json beside the budgets' own and Read-KeptBinary gives them back to the next gate's pair. Every
# `occupancy:` key the map holds (a carried verdict's) is dropped and the step's own written. A chain
# is taken only for a flight whose entry says its pair read `paired` and left the column green: a quiet
# over stays red whatever its pair (docs/ci/gate-occupancy.md, "An over judged by a pair"), and its pair never
# lengthens a chain, whatever the step's own map says. Returns $null when there is nothing to write or
# drop, so a gate that paired nothing leaves the map as it was.
function Merge-OccupancyPairChains {
  param($Chains, $Occupancy)
  $pairs = { param($m) if ($m -is [Collections.IDictionary]) { foreach ($k in @($m.Keys)) { [pscustomobject]@{ Name = "$k"; Value = $m[$k] } } }
                       elseif ($null -ne $m) { foreach ($p in @($m.PSObject.Properties)) { [pscustomobject]@{ Name = $p.Name; Value = $p.Value } } } }
  $field = { param($o, [string]$n) if ($o -is [Collections.IDictionary]) { if ($o.Contains($n)) { $o[$n] } } elseif ($null -ne $o -and $o.PSObject.Properties[$n]) { $o.$n } }
  $oc = & $field $Occupancy 'pair_chains'
  $greened = @(@(& $field $Occupancy 'entries') | Where-Object { $p = & $field $_ 'pair'; $null -ne $p -and "$(& $field $p 'verdict')" -eq 'paired' -and "$(& $field $p 'state')" -eq 'green' } | ForEach-Object { "$(& $field $_ 'id')" })
  $own = @(& $pairs $oc | Where-Object { $_.Name -in $greened }); $had = @(& $pairs $Chains)
  if (-not $own.Count -and -not @($had | Where-Object { $_.Name -like 'occupancy:*' }).Count) { return $null }
  $out = [ordered]@{}
  foreach ($e in $had) { if ($e.Name -notlike 'occupancy:*') { $out[$e.Name] = $e.Value } }
  foreach ($e in $own) { $out["occupancy:$($e.Name)"] = [int]$e.Value }
  return $out
}

# Why the occupancy column is red, for the gate's `OCCUPANCY RED:` line (T327): a steady pair that says
# a pass costs the tip more; a quiet over whose pair read `pass` or `paired`, which stays red (a quiet
# over is never turned green by a pair until the owner chooses so; docs/ci/gate-occupancy.md, "What the
# owner decides about the pair", point 1); or a quiet over with no pair, or one its pair could not settle.
function Get-OccupancyRedWhy {
  param($Occupancy)
  $all = if ($null -ne $Occupancy -and $Occupancy.PSObject.Properties['entries']) { @($Occupancy.entries) } else { @() }
  $entries = @($all | Where-Object { $null -ne $_ -and $_.PSObject.Properties['pair'] -and $_.pair })
  if (@($entries | Where-Object { $_.pair.verdict -eq 'pair-over' }).Count) { return 'a steady pair says a pass costs the tip more than the kept binary' }
  $held = @($entries | Where-Object { $_.pair.state_before -eq 'red' -and $_.pair.verdict -in 'pass', 'paired' } | ForEach-Object { "$($_.id) $($_.pair.verdict)" })
  if ($held.Count) { return "a pass past its limit on a quiet machine, red whatever its pair against the kept binary read ($($held -join ', ')): a quiet over is not turned green by a pair, so the merge is the owner's" }
  return 'a pass past its limit on a quiet machine'
}

function Start-GateProcess {
  <#
  .SYNOPSIS
    A pwsh script as a process of its own, its whole stdout and stderr in two files: a leg's verdict
    is read from what it wrote, never from a redirect in this process that caught one line (b71's
    weaker-card leg: dev.ps1 sends CTest's lines to the host, so `*>` here kept dev.ps1's one line).
    -NoWait returns the process at once (the suites of a wave, the Linux leg); -Detached does too,
    and the process shares neither this one's console nor any handle of it, so it outlives it and
    holds nothing a reader of this process's output waits on (the server leg; T231). On Linux a
    detached leg is started as -NoWait is.
    Otherwise this waits and returns the exit code. Every path it is given is absolute: nothing a
    gate starts writes where its working directory happens to be.
  #>
  param([Parameter(Mandatory)][string]$Script, [string[]]$Arguments = @(), [Parameter(Mandatory)][string]$Log,
        [Parameter(Mandatory)][string]$WorkingDirectory, [switch]$NoWait, [switch]$Detached)
  foreach ($p in $Script, $Log, $WorkingDirectory) {
    if (-not [IO.Path]::IsPathRooted($p)) { throw "Start-GateProcess: '$p' is not an absolute path" }
  }
  $pwsh = (Get-Process -Id $PID).Path
  $line = ConvertTo-CommandLine (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $Script) + $Arguments)
  $sp = @{ FilePath = $pwsh; ArgumentList = $line; WorkingDirectory = $WorkingDirectory; PassThru = $true
           RedirectStandardOutput = $Log; RedirectStandardError = "$Log.err" }
  if ($Detached -and $IsWindows) {
    # **A detached leg inherits no handle of this process** (T231). A redirect makes Start-Process
    # create the child with handle inheritance on (CreateProcess's bInheritHandles, which .NET sets
    # whenever a stream is redirected), so the leg and everything it starts held every inheritable
    # handle this process had, the launching shell's redirected stdout among them, and a shell
    # reading that redirection waited three hours past a verdict already written (batch 75). A
    # hidden window does not change it, and neither does -NoNewWindow. Start-Process with no
    # redirect and no -NoNewWindow goes through ShellExecuteEx, which creates the process with
    # inheritance off; that process, a pwsh of its own with a hidden console, then starts the leg
    # with the two log files and waits for it, so the leg inherits only its handles, and the id
    # returned is alive exactly as long as the leg, whose exit code it exits with.
    $q = { param($v) "'" + ("$v" -replace "'", "''") + "'" }
    # A start that fails in the wrapper would die in its hidden console with no leg and no verdict,
    # so its error goes to "$Log.err" and the wrapper exits 1 (T231's mend).
    $inner = "try { `$p = Start-Process -FilePath $(& $q $pwsh) -ArgumentList $(& $q $line) -WorkingDirectory $(& $q $WorkingDirectory) " +
             "-RedirectStandardOutput $(& $q $Log) -RedirectStandardError $(& $q "$Log.err") -NoNewWindow -PassThru -ErrorAction Stop } " +
             "catch { try { Set-Content -LiteralPath $(& $q "$Log.err") -Value ('the leg did not start: ' + `$_.Exception.Message) } catch { }; exit 1 }; " +
             "`$null = `$p.Handle; `$p.WaitForExit(); exit `$p.ExitCode"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($inner))
    $sp = @{ FilePath = $pwsh; ArgumentList = "-NoProfile -ExecutionPolicy Bypass -EncodedCommand $encoded"
             WorkingDirectory = $WorkingDirectory; PassThru = $true; WindowStyle = 'Hidden' }
  } else { $sp.NoNewWindow = $true }
  $proc = Start-Process @sp
  $null = $proc.Handle   # without the handle taken now, ExitCode reads empty once the process is gone
  if ($Detached -or $NoWait) { return $proc }
  $proc.WaitForExit()
  $proc.ExitCode
}

function Wait-GateLeftovers {
  <#
  .SYNOPSIS
    What a gate under -EarlySuites that ends part-way (an error of the script, Ctrl+C) had running,
    waited for one by one and ended by nobody (T400): with a suite beside the builds, a gate can stop
    with one going, and the gate ends no process. A run that is already over is passed by in silence.
    A gate without the switch never calls it.
    Each line goes to the host: a stopped pipeline takes no more output, and its `finally` is where
    this is called.
  .PARAMETER Runs
    Objects of { Name; Process }.
  #>
  param([object[]]$Runs = @())
  foreach ($r in @($Runs | Where-Object { $null -ne $_ })) {
    if ($r.Process.HasExited) { continue }
    Write-Host "the gate stopped early with $($r.Name) running ($($r.Process.Id)): waited for, not ended $((Get-Date).ToString('HH:mm:ss'))"
    $r.Process.WaitForExit()
    Write-Host "$($r.Name) ran out, exit $($r.Process.ExitCode) $((Get-Date).ToString('HH:mm:ss')); no verdict is written"
  }
}

function Get-PipelineCacheRecord {
  <#
  .SYNOPSIS
    What a run's pipeline cache directory holds (T292; docs/ci/a-runs-pipeline-cache.md): the bytes of
    every file under it, the cache files (`<vendor>-<device>-<driver>.bin`, one a test executable) and
    the part files left beside them. A part is `<file>.part-` and exactly 27 lower-case hexadecimal
    digits, as `is_pipeline_cache_part` (domain/gfx/src/pipeline_cache.cpp) has it; a temporary copy is
    in the bytes and in neither count. Never throws: the gate's verdict does not depend on it, so a
    directory that cannot be read whole gives what was read and `why`: an entry that goes while it is
    listed (a part another process merged) costs its own count and no other's.
  #>
  param([Parameter(Mandatory)][string]$Directory)
  $record = [pscustomobject]@{ bytes = [long]0; files = 0; part_files = 0; why = '' }
  $faults = @()
  try {
    foreach ($f in @(Get-ChildItem -LiteralPath $Directory -Recurse -File -Force -ErrorAction SilentlyContinue -ErrorVariable faults)) {
      try { $record.bytes += $f.Length } catch { $record.why = $_.Exception.Message; continue }
      if ($f.Name -cmatch '\.bin\z') { $record.files++ }
      elseif ($f.Name -cmatch '\.bin\.part-[0-9a-f]{27}\z') { $record.part_files++ }
    }
    if (@($faults).Count) { $record.why = "$(@($faults)[0])" }
  } catch { $record.why = $_.Exception.Message }
  $record
}

Export-ModuleMember -Function Get-PipelineCacheRecord, Get-GateFilters, Get-WeakerCardFilter, Get-ReachFault, Split-ReachAlternatives, Get-CTestCommand,
  Get-CTestList, Get-ReachSelection, Get-ReachAdded, ConvertTo-NameFilter, Get-SplitPlan, ConvertTo-CommandLine, Read-CTestLog,
  Test-NoCaseByDesign, Get-SuiteState, Get-RerunPlan, Test-RunExplained, Get-IntegrityFindings, Read-ContainerVerdict,
  Read-LegVerdict, Get-WorktreeDirt, Get-TreeLitter, Get-TreeEntries, Start-GateProcess, Wait-GateLeftovers, Get-GateSteps, Get-BudgetStepState,
  Read-BudgetBusyRuns, Read-BudgetPairedRuns, Read-BudgetPairLines, Get-BudgetRedWhy, Get-BinaryDigest, Get-BudgetInputs, Find-BudgetCarry, Get-FoldPlan, Get-OpenStepsText,
  Get-CaptureRaw, Remove-CaptureRaw, Read-BudgetBoardPower, Format-OccupancyLines, Merge-OccupancyPairChains, Get-OccupancyRedWhy
