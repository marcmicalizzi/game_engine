# What a build and a test run write down about themselves (tools/dev.ps1; roadmap T401;
# docs/ci/run-records.md): the time-stamped edge lines and the test ledger. The compiler cache's
# line is tools/lib/CompilerCache.psm1's. Tested by tools/build-tree.Tests.ps1, which registering a
# test of its own would have needed cmake/ for.
#
# These are records for a reader. Nothing in the tree reads one to decide anything, and
# tools/dev.ps1 calls all of it through one best-effort function, so a record that cannot be
# written is one line on the console and never a failed build or a failed test run.

Set-StrictMode -Version Latest

function Format-RunEdge {
  <#
  .SYNOPSIS
    One edge of a run: `edge: <date> <time> <preset> <what> (<seconds since -Since>, <detail>)`.
    Every one starts with `edge: `, so a night's log is searched by that. Times and seconds are in
    the invariant culture, here and in the ledger: a line reads the same whatever the machine's is.
  #>
  param(
    [Parameter(Mandatory)][string]$Edge,
    [Parameter(Mandatory)][string]$Preset,
    [Parameter(Mandatory)][datetime]$At,
    [AllowNull()][object]$Since,
    [AllowEmptyString()][string]$Detail
  )
  $culture = [cultureinfo]::InvariantCulture
  $notes = @()
  if ($null -ne $Since) { $notes += "$(($At - [datetime]$Since).TotalSeconds.ToString('F1', $culture)) s" }
  if ($Detail) { $notes += $Detail }
  $tail = if ($notes.Count -gt 0) { " ($($notes -join ', '))" } else { '' }
  return "edge: $($At.ToString('yyyy-MM-dd HH:mm:ss', $culture)) $Preset $Edge$tail"
}

function ConvertFrom-CTestSummary {
  <#
  .SYNOPSIS
    The counts and names at the end of one ctest's output: Passed, Failed, Skipped, FailedTests.
  .DESCRIPTION
    CTest counts a test that exited with its SKIP_RETURN_CODE among the passed ones ("100% tests
    passed, 0 tests failed out of 1" over a single skipped test) and names it under "The following
    tests did not run", so Passed here is the total less the failed and the skipped. A disabled test
    is in that list and in no count. With no summary line the three counts are $null, which is "not
    known", unless ctest exited 0: that is a selection that held no test, and they are zero.
  #>
  param([AllowNull()][AllowEmptyCollection()][AllowEmptyString()][string[]]$Lines, [int]$Exit = 0)
  $total = $null
  $failed = $null
  $names = @{ failed = [System.Collections.Generic.List[string]]::new(); other = [System.Collections.Generic.List[string]]::new() }
  $section = ''
  foreach ($line in @($Lines)) {
    if ("$line" -match '^\s*\d+% tests passed, (\d+) tests? failed out of (\d+)') {
      $failed = [int]$Matches[1]
      $total = [int]$Matches[2]
    } elseif ("$line" -match '^The following tests FAILED:') { $section = 'failed' }
    elseif ("$line" -match '^The following tests did not run:') { $section = 'other' }
    elseif ($section -and "$line" -match '^\s*\d+ - (\S+) \(([^)]*)\)') {
      if ($section -eq 'failed' -or $Matches[2] -eq 'Skipped') { $names[$section].Add($Matches[1]) }
    }
  }
  if ($null -eq $total -and $Exit -eq 0) { $total = 0; $failed = 0 }
  $known = $null -ne $total
  return [pscustomobject]@{
    Passed = $(if ($known) { $total - $failed - $names.other.Count } else { $null })
    Failed = $failed
    Skipped = $(if ($known) { $names.other.Count } else { $null })
    FailedTests = $names.failed.ToArray()
  }
}

function Get-TreeIdentity {
  <#
  .SYNOPSIS
    What a run ran on: Commit and Tree (HEAD's commit and its tree's hash), Dirty (whether anything
    differs from it, untracked files included, as `test -Affected` counts them) and BaseCommit
    (-Base resolved). $null for what git does not answer, as in a directory that is not a checkout.
  .DESCRIPTION
    The tree's hash is beside the commit's because a branch rebased or picked onto the gate has new
    commits, and a clean run on the same tree tested the same files whatever the commit is called.
    --no-optional-locks: a status that refreshes the index would take its lock from another git
    command in the same checkout.
  #>
  param([Parameter(Mandatory)][string]$Root, [AllowEmptyString()][string]$Base)
  $id = [pscustomobject]@{ Commit = $null; Tree = $null; Dirty = $null; BaseCommit = $null }
  $head = @(& git --no-optional-locks -C $Root rev-parse HEAD 'HEAD^{tree}' 2>$null)
  if ($LASTEXITCODE -ne 0 -or $head.Count -ne 2) { return $id }
  $id.Commit = "$($head[0])"
  $id.Tree = "$($head[1])"
  $status = @(& git --no-optional-locks -C $Root status --porcelain 2>$null)
  if ($LASTEXITCODE -eq 0) { $id.Dirty = $status.Count -gt 0 }
  if ($Base) {
    $at = @(& git --no-optional-locks -C $Root rev-parse --verify --quiet "${Base}^{commit}" 2>$null)
    if ($LASTEXITCODE -eq 0 -and $at.Count -eq 1) { $id.BaseCommit = "$($at[0])" }
  }
  return $id
}

function ConvertTo-TestLedgerLine {
  <#
  .SYNOPSIS
    One `tools/dev.ps1 test` as one line of JSON (docs/ci/run-records.md has the fields).
  .PARAMETER Run
    Began, Preset, Filter, Affected, Base, Jobs, NoDriver, SkipInvariantGpu, Case (-Case's pattern, or
    empty), Cases (how many it ran; $null until they are counted), Identity (Get-TreeIdentity's, or
    $null) and Passes: one entry for each ctest begun, with Seconds, Exit
    ($null while it runs), Summary (ConvertFrom-CTestSummary's) and Log (a file name, or empty).
  #>
  param([Parameter(Mandatory)][object]$Run, [Parameter(Mandatory)][datetime]$Ended)
  $passes = @($Run.Passes)
  $ended_ = @($passes | Where-Object { $null -ne $_.Exit })
  $counted = @($ended_ | Where-Object { $null -ne $_.Summary -and $null -ne $_.Summary.Passed })
  $known = $passes.Count -gt 0 -and $counted.Count -eq $passes.Count
  $sum = {
    param([string]$field)
    if (-not $known) { return $null }
    $n = 0
    foreach ($p in $counted) { $n += $p.Summary.$field }
    return $n
  }
  $passed = & $sum 'Passed'
  $failed = & $sum 'Failed'
  $skipped = & $sum 'Skipped'
  $result = if ($passes.Count -eq 0) { 'not-run' }
    elseif (@($ended_ | Where-Object { $_.Exit -ne 0 }).Count -gt 0) { 'failed' }
    elseif ($ended_.Count -lt $passes.Count) { 'interrupted' }
    elseif ($skipped -gt 0) { 'skipped' }
    elseif (($known -and $passed -eq 0) -or ($Run.Case -and 0 -eq $Run.Cases)) { 'empty' }
    else { 'passed' }
  $seconds = 0.0
  foreach ($p in $ended_) { $seconds += $p.Seconds }
  $id = $Run.Identity
  $stamp = 'yyyy-MM-ddTHH:mm:sszzz'
  $culture = [cultureinfo]::InvariantCulture
  $entry = [ordered]@{
    began = ([datetime]$Run.Began).ToString($stamp, $culture)
    ended = $Ended.ToString($stamp, $culture)
    commit = $(if ($id) { $id.Commit } else { $null })
    tree = $(if ($id) { $id.Tree } else { $null })
    dirty = $(if ($id) { $id.Dirty } else { $null })
    preset = "$($Run.Preset)"
    select = $(if ($Run.Filter) { 'filter' } elseif ($Run.Affected) { 'affected' } else { 'all' })
    filter = $(if ($Run.Filter) { "$($Run.Filter)" } else { $null })
    base = $(if ($Run.Affected) { "$($Run.Base)" } else { $null })
    base_commit = $(if ($Run.Affected -and $id) { $id.BaseCommit } else { $null })
    jobs = [int]$Run.Jobs
    no_driver = [bool]$Run.NoDriver
    skip_invariant_gpu = [bool]$Run.SkipInvariantGpu
    case = $(if ($Run.Case) { "$($Run.Case)" } else { $null })
    cases = $Run.Cases
    result = $result
    passed = $passed
    failed = $failed
    skipped = $skipped
    seconds = [Math]::Round($seconds, 1)
    failed_tests = [string[]]@($ended_ | Where-Object { $_.Summary } | ForEach-Object { $_.Summary.FailedTests })
    logs = [string[]]@($passes | Where-Object { $_.Log } | ForEach-Object { "$($_.Log)" })
  }
  return ($entry | ConvertTo-Json -Compress -Depth 4)
}

function Add-LedgerLine {
  <#
  .SYNOPSIS
    One line added at the end of -Path, whole, whoever else is adding one; throws when it cannot.
  .DESCRIPTION
    The file is opened for this process alone, the line written by one call and the file closed.
    Two runs at once therefore take turns: an open that finds the file held is tried again for up to
    -WaitMs. (.NET's append mode shared between writers is not enough: each writes at the end it
    found when it opened, so two of them can write over each other.) A last line with no line end,
    which a process killed in the write could leave, is closed first, so one torn line never spoils
    the next.
  #>
  param(
    [Parameter(Mandatory)][string]$Path,
    [Parameter(Mandatory)][string]$Line,
    [int]$WaitMs = 5000
  )
  $ErrorActionPreference = 'Stop'
  if ($Line -match '[\r\n]') { throw 'a ledger line is one line' }
  $clock = [System.Diagnostics.Stopwatch]::StartNew()
  while ($true) {
    $stream = $null
    try {
      $stream = [System.IO.FileStream]::new($Path, [System.IO.FileMode]::OpenOrCreate, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
      $text = "$Line`n"
      if ($stream.Length -gt 0) {
        [void]$stream.Seek(-1, [System.IO.SeekOrigin]::End)
        if ($stream.ReadByte() -ne 10) { $text = "`n$text" }
      }
      $bytes = [System.Text.UTF8Encoding]::new($false).GetBytes($text)
      $stream.Write($bytes, 0, $bytes.Length)
      $stream.Flush()
      return
    } catch {
      # Only a file somebody holds is worth waiting for: a missing directory or a refused access
      # will be the same in five seconds.
      $why = $_.Exception.GetBaseException()
      $held = $why -is [System.IO.IOException] -and $why -isnot [System.IO.DirectoryNotFoundException] -and $why -isnot [System.IO.PathTooLongException]
      if (-not $held -or $clock.ElapsedMilliseconds -ge $WaitMs) { throw $why }
    } finally {
      if ($stream) { $stream.Dispose() }
    }
    Start-Sleep -Milliseconds 25
  }
}

Export-ModuleMember -Function Format-RunEdge, ConvertFrom-CTestSummary, Get-TreeIdentity, ConvertTo-TestLedgerLine, Add-LedgerLine
