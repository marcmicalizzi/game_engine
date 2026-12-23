#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/tidy-survey.ps1. Runs under CTest as `tools.tidy_survey`.

.DESCRIPTION
  Writes a build log in the shape a build with ENGINE_CLANG_TIDY=ON prints (roadmap T16;
  docs/ci/clang-tidy.md, "The survey") and reads the tables the tool makes of it: a header's
  finding printed by two units counted once, a finding the adoption list made an error counted
  as its check, a line naming two checks counted under the first, a compiler diagnostic and a file
  outside the layers left out and said, a path through `..` found under its module, a module with
  no finding listed when the module graph is given, the same from a gzip of the log, and the CSV.

  Writes into its own directory under the system temp directory, named by a GUID, and removes it.
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$tool = Join-Path $PSScriptRoot 'tidy-survey.ps1'
$work = Join-Path ([System.IO.Path]::GetTempPath()) ("engine-tidy-survey-" + [guid]::NewGuid().ToString('N'))
$root = Join-Path $work 'tree'
New-Item -ItemType Directory -Force -Path $root | Out-Null
$failures = 0
function Assert-True([bool]$condition, [string]$what) {
  if (-not $condition) {
    Write-Host "FAIL: $what" -ForegroundColor Red
    $script:failures++
  }
}

try {
  $r = $root.Replace('\', '/')
  $log = Join-Path $work 'build.log'
  $lines = @(
    '[1/4] Building CXX object core/base/CMakeFiles/engine_base.dir/src/a.cpp.o',
    "$r/core/base/include/core/base/a.h:10:3: warning: use nullptr [modernize-use-nullptr]",
    '   10 |   p = NULL;',
    "$r/core/base/src/a.cpp:4:1: warning: variable 'x' can be declared 'const' [misc-const-correctness]",
    '[2/4] Building CXX object core/ids/CMakeFiles/engine_ids.dir/src/b.cpp.o',
    "$r/core/base/include/core/base/a.h:10:3: warning: use nullptr [modernize-use-nullptr]",
    "$r/core/ids/src/b.cpp:7:9: error: use nullptr [modernize-use-nullptr,-warnings-as-errors]",
    "$r/core/ids/src/../src/b.cpp:9:2: warning: two names [bugprone-narrowing-conversions,cppcoreguidelines-narrowing-conversions]",
    "$r/core/ids/src/b.cpp:9:2: note: this is a note and no finding",
    '[3/4] Building CXX object apps/engine_cli/CMakeFiles/engine_engine_cli.dir/main.cpp.o',
    "$r/apps/engine_cli/main.cpp:3:5: warning: unused variable 'y' [clang-diagnostic-unused-variable]",
    "$r/third_party/x/x.h:1:1: warning: use nullptr [modernize-use-nullptr]",
    "$r/apps/engine_cli/main.cpp:8:5: warning: enum is wide [performance-enum-size]",
    '[4/4] Linking CXX executable bin/engine-cli'
  )
  [System.IO.File]::WriteAllLines($log, [string[]]$lines)
  $modules = Join-Path $work 'modules.json'
  [System.IO.File]::WriteAllText($modules,
    '{"modules":[{"name":"base","path":"core/base"},{"name":"time","path":"core/time"},{"name":"schemas","path":"schemas"}]}')
  $csv = Join-Path $work 'out.csv'

  $out = @(& $tool -Log $log -Root $root -Modules $modules -Csv $csv)
  $text = $out -join "`n"
  Assert-True ($out[0] -like 'Findings: 5 distinct *over 4 checks and 3 modules.*') "the totals: $($out[0])"
  Assert-True ($out[0] -like '*printed 8 finding lines*') "the printed lines: $($out[0])"
  Assert-True ($out[0] -like '*Left out: 1 compiler diagnostics tidy repeated, 1 findings in files outside the layers.') "what is left out: $($out[0])"
  Assert-True ($text.Contains('| modernize | 2 | 0 | 0 | 0 | 0 | 0 | 2 |')) 'the family row counts a header once and an error as its check'
  Assert-True ($text.Contains('| performance | 0 | 0 | 0 | 0 | 1 | 0 | 1 |')) 'the family row of an app'
  Assert-True ($text.Contains('| **all** | 4 | 0 | 0 | 0 | 1 | 0 | 5 |')) 'the layers'' totals'
  Assert-True ($text.Contains('| `modernize-use-nullptr` | 2 | 2 |')) 'a check''s findings and its modules'
  Assert-True ($text.Contains('| `bugprone-narrowing-conversions` | 1 | 1 |')) 'two names on a line are the first'
  Assert-True (-not $text.Contains('cppcoreguidelines-narrowing-conversions')) 'the second name is not counted'
  Assert-True ($text.Contains('| `core/ids` | 2 | 2 | `bugprone-narrowing-conversions` 1, `modernize-use-nullptr` 1 |')) 'a module''s row, a path through .. included'
  Assert-True ($text.Contains('| `core/time` | 0 | 0 |  |')) 'a module with no finding is listed from the graph'
  Assert-True (-not $text.Contains('schemas`')) 'a module outside the layers is not listed'
  $rows = @(Get-Content -LiteralPath $csv)
  Assert-True ($rows[0] -eq 'module,check,findings' -and $rows.Count -eq 6) "the CSV's rows: $($rows.Count)"
  Assert-True ($rows -contains 'core/base,modernize-use-nullptr,1') 'the CSV''s row of a header'

  # The same from a gzip, which is how a whole tree's log is kept.
  $gz = Join-Path $work 'build.log.gz'
  $file = [System.IO.File]::Create($gz)
  $zip = [System.IO.Compression.GZipStream]::new($file, [System.IO.Compression.CompressionMode]::Compress)
  $bytes = [System.IO.File]::ReadAllBytes($log)
  $zip.Write($bytes, 0, $bytes.Length)
  $zip.Dispose()
  $file.Dispose()
  $again = @(& $tool -Log $gz -Root $root -Modules $modules)
  Assert-True (($again -join "`n") -eq $text) 'a gzip of the log gives the same tables'

  # -Top folds the rest into one row.
  $folded = @(& $tool -Log $log -Root $root -Top 1) -join "`n"
  Assert-True ($folded.Contains('| the other 3 checks | 3 | |')) 'the checks past -Top are one row'
}
finally {
  Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures -gt 0) {
  Write-Host "tidy-survey tests: $failures failure(s)" -ForegroundColor Red
  exit 1
}
Write-Host 'tidy-survey tests: every case as expected'
exit 0
