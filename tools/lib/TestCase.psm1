# One doctest case alone, through CTest (roadmap T524; docs/ci/one-case.md): what `-Case` means to
# tools/dev.ps1 test and to tools/linux-build.ps1 -Test, once for both. The other half is the shared
# test main (tests/support/test_main.cpp), which reads the pattern from ENGINE_TEST_CASE and says on
# standard error as each case begins; those lines, in CTest's log, are what is counted here. Tested by
# tools/build-tree.Tests.ps1, beside dev.ps1's use of it, and tools/linux-build.Tests.ps1.
#
# The count is of cases begun and not of cases passed: a sanitizer ends the process inside the case,
# and a case that began and failed is CTest's failure to report. What is judged here is only that a
# run asked for a case ran one.

Set-StrictMode -Version Latest

function Get-TestCaseRefusal {
  <#
  .SYNOPSIS
    Why a -Case is refused before anything runs, in one line, or '' when it is not. The value is not
    echoed: it may hold a line's end.
  #>
  param([AllowNull()][AllowEmptyString()][string]$Case)
  if ([string]::IsNullOrWhiteSpace($Case)) { return '-Case is a doctest case''s whole name, * and ? its wildcards, and it is empty' }
  if ($Case -match '[\x00-\x1f\x7f]') { return '-Case holds a control character, and no case''s name does' }
  return ''
}

function ConvertTo-TestCasePattern {
  <#
  .SYNOPSIS
    A case's name as a doctest filter that is one pattern and matches that name.
  .DESCRIPTION
    doctest splits a filter at commas, so a name that holds one would become two patterns that each
    match some other case or none: a comma becomes `?`, any one character. So does a backslash, which
    is doctest's own escape. A run of characters outside ASCII becomes `*`: a name is UTF-8 in the
    executable, where such a character is several bytes, and the environment of a Windows process
    hands it over in the machine's code page. What the pattern may then match besides is seen in the
    names a run prints (Get-TestCaseVerdict).
  #>
  param([Parameter(Mandatory)][string]$Case)
  return [regex]::Replace($Case, '[^\x00-\x7f]+', '*').Replace(',', '?').Replace('\', '?')
}

function Get-TestCaseSelection {
  <#
  .SYNOPSIS
    The ctest arguments that leave only the tests whose cases a pattern can choose among.
  .DESCRIPTION
    `unit` is the label of every test that runs the shared test main over an executable's cases. A
    bench's smoke run, the lint, the documentation check, the structure check and the tools' own tests
    do not have it, and would each pass without having looked for the case. The other two labels are
    of tests that have `unit` and name their cases on their own command line, which runs none.
  #>
  return @('-L', '^unit$', '-LE', '^(frame_loop|generators)$')
}

function Get-TestCaseVerdict {
  <#
  .SYNOPSIS
    What a CTest log says of the cases a pattern ran: Ok (at least one), Cases (how many) and Lines
    (each test that ran some with the cases' names, the ones that ran none, and the count, for the
    console).
  .DESCRIPTION
    A test's count is the highest number it gave a case, so a test run again in the same log
    (`--repeat`) counts its cases once. -Log is the path of a LastTest.log, or nothing where the run
    left none, which is a run that started no test.
  #>
  param(
    [AllowNull()][AllowEmptyString()][string]$Log,
    [Parameter(Mandatory)][string]$Pattern
  )
  $tests = [ordered]@{}
  if ($Log -and (Test-Path -LiteralPath $Log -PathType Leaf)) {
    $current = $null
    foreach ($line in [System.IO.File]::ReadLines((Resolve-Path -LiteralPath $Log).ProviderPath)) {
      if ($line -match '^\d+/\d+ Test: (\S+)$') {
        $name = $Matches[1]
        if (-not $tests.Contains($name)) {
          $tests[$name] = [pscustomobject]@{ Name = $name; Cases = 0; Names = [System.Collections.Generic.List[string]]::new() }
        }
        $current = $tests[$name]
        continue
      }
      # Not held to the line's start: standard output, which is buffered, can end in the middle of one.
      if ($null -ne $current -and $line -match 'engine-test: case (\d+) begins: (.*)$') {
        $number = [int]$Matches[1]
        $case = $Matches[2]
        if ($number -gt $current.Cases) { $current.Cases = $number }
        if (-not $current.Names.Contains($case)) { $current.Names.Add($case) }
      }
    }
  }
  $ran = @($tests.Values | Where-Object { $_.Cases -gt 0 })
  $none = @($tests.Values | Where-Object { $_.Cases -eq 0 } | ForEach-Object { $_.Name })
  $cases = 0
  $lines = @()
  foreach ($test in $ran) {
    $cases += $test.Cases
    # Every match by name up to eight a test: a `?` that let a second case in shows which one it was,
    # and a `*` that let in a whole suite does not fill the console. CTest's log has them all.
    $more = $test.Names.Count - 8
    $lines += "test-case: $($test.Name) ran $($test.Cases): $(@($test.Names | Select-Object -First 8) -join ' | ')$(if ($more -gt 0) { " | and $more more" })"
  }
  if ($none.Count -gt 0) { $lines += "test-case: ran none: $($none -join ', ')" }
  $lines += if ($cases -gt 0) { "test-case: '$Pattern' ran $cases case(s) in $($ran.Count) of $($tests.Count) test(s) started" }
    elseif ($tests.Count -gt 0) { "test-case: '$Pattern' ran no case in the $($tests.Count) test(s) started, which is a failure: a case is named whole, or with * (docs/ci/one-case.md)" }
    else { "test-case: '$Pattern' ran no case, which is a failure: no test that holds cases was selected (docs/ci/one-case.md)" }
  return [pscustomobject]@{ Ok = $cases -gt 0; Cases = $cases; Lines = [string[]]$lines }
}

Export-ModuleMember -Function Get-TestCaseRefusal, ConvertTo-TestCasePattern, Get-TestCaseSelection, Get-TestCaseVerdict
