#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/unsafe-buffer-count.ps1 (roadmap T15). Runs under CTest as
  `tools.unsafe_buffer_count`.

.DESCRIPTION
  No compiler runs: a small tree of modules and a log in Clang 18's own words are written into a
  temporary directory, and the table is read back. What is held: a place is counted once however
  many translation units report it; the kind follows the variable Clang names, and a place it names
  no variable for is `unnamed`; tests, benches, third-party and generated code are left out; other
  warnings are not read; a module is called free of sites only when the log compiled a source of it, and apart from
  one that reads a site in another module's header; a log with a compile error, with no such
  warning at all or with no line naming a compiled source is refused; and a log taken without the
  naming flag counts the same places.

      pwsh tools/unsafe-buffer-count.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot 'unsafe-buffer-count.ps1'
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$root = Join-Path ([IO.Path]::GetTempPath()) "engine-unsafe-buffer-$([guid]::NewGuid().ToString('N'))"

function Set-File([string]$rel, [string]$text) {
  $path = Join-Path $root $rel
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
  [IO.File]::WriteAllText($path, ($text -replace "`r`n", "`n"), (New-Object System.Text.UTF8Encoding $false))
  return $path
}
function Invoke-Count([string]$log, [switch]$Markdown) {
  $out = (& $tool -Log $log -Root $root -Markdown:$Markdown *>&1 | Out-String) -replace "`r`n", "`n"
  return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $out }
}
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what) }
}

try {
  # Six modules and an app: one with sites, one with sites in a public header alone, one clean, one
  # whose own name is bench, one of headers only, one the log never compiles.
  Set-File 'core/bytes/CMakeLists.txt' "engine_module(NAME bytes LAYER core)`n" | Out-Null
  Set-File 'core/bytes/src/bytes.cpp' "int a;`n" | Out-Null
  Set-File 'domain/grid/CMakeLists.txt' "engine_module(NAME grid LAYER domain)`n" | Out-Null
  Set-File 'domain/grid/src/grid.cpp' "int a;`n" | Out-Null
  Set-File 'domain/clean/CMakeLists.txt' "engine_module(NAME clean LAYER domain)`n" | Out-Null
  Set-File 'domain/clean/src/clean.cpp' "int a;`n" | Out-Null
  Set-File 'core/vocab/CMakeLists.txt' "engine_module(NAME vocab LAYER core)`n" | Out-Null
  Set-File 'core/vocab/include/core/vocab/vocab.h' "#pragma once`n" | Out-Null
  Set-File 'core/vocab/tests/vocab_tests.cpp' "int a;`n" | Out-Null
  Set-File 'systems/late/CMakeLists.txt' "engine_module(NAME late LAYER systems)`n" | Out-Null
  Set-File 'systems/late/src/late.cpp' "int a;`n" | Out-Null
  Set-File 'foundation/bench/CMakeLists.txt' "engine_module(NAME bench LAYER foundation)`n" | Out-Null
  Set-File 'foundation/bench/src/bench.cpp' "int a;`n" | Out-Null
  Set-File 'apps/tool/CMakeLists.txt' "engine_app(NAME tool SOURCES main.cpp)`n" | Out-Null
  Set-File 'apps/tool/main.cpp' "int main() {}`n" | Out-Null
  Set-File 'apps/CMakeLists.txt' "add_subdirectory(tool)`n" | Out-Null

  $flag = '[-Wunsafe-buffer-usage]'
  $absolute = ($root -replace '\\', '/')
  $log = Set-File 'named.log' @"
[1/9] Building CXX object core/bytes/CMakeFiles/engine_bytes.dir/src/bytes.cpp.o
../../core/bytes/src/bytes.cpp:10:17: warning: 'p' is an unsafe pointer used for buffer access $flag
   10 | int f(const int* p) {
../../core/bytes/src/bytes.cpp:11:3: note: used in buffer access here
../../core/bytes/src/bytes.cpp:12:3: note: used in pointer arithmetic here
../../core/bytes/src/bytes.cpp:10:17: note: change type of 'p' to 'std::span' to preserve bounds information
../../core/bytes/src/bytes.cpp:20:7: warning: 'a' is an unsafe buffer that does not perform bounds checks $flag
../../core/bytes/src/bytes.cpp:21:3: note: used in buffer access here
../../core/bytes/src/bytes.cpp:22:3: note: used in buffer access here
../../core/bytes/src/bytes.cpp:30:5: warning: unsafe buffer access $flag
../../core/bytes/src/bytes.cpp:31:5: warning: unsafe pointer arithmetic $flag
../../core/bytes/src/bytes.cpp:32:5: warning: function 'memcpy' is unsafe $flag
../../core/bytes/src/bytes.cpp:33:5: warning: unused variable 'q' [-Wunused-variable]
../../core/bytes/src/bytes.cpp:33:9: note: used in buffer access here
[2/9] Building CXX object domain/grid/CMakeFiles/engine_grid.dir/src/grid.cpp.o
$absolute/domain/grid/include/domain/grid/grid.h:5:9: warning: unsafe buffer access $flag
../../core/bytes/src/bytes.cpp:30:5: warning: unsafe buffer access $flag
[3/9] Building CXX object apps/tool/CMakeFiles/engine_tool.dir/main.cpp.o
../../domain/grid/include/domain/grid/grid.h:5:9: warning: unsafe buffer access $flag
[4/9] Building CXX object domain/clean/CMakeFiles/engine_clean.dir/src/clean.cpp.o
[6/9] Building CXX object foundation/bench/CMakeFiles/engine_bench.dir/src/bench.cpp.o
[5/9] Building CXX object core/vocab/CMakeFiles/engine_vocab_tests.dir/tests/vocab_tests.cpp.o
../../core/vocab/tests/vocab_tests.cpp:3:9: warning: unsafe buffer access $flag
../../domain/grid/bench/grid_bench.cpp:3:9: warning: unsafe buffer access $flag
../../third_party/lib/lib.h:3:9: warning: unsafe buffer access $flag
_deps/jolt-src/core/Body.h:3:9: warning: unsafe buffer access $flag
domain/grid/generated/grid.schema.h:3:9: warning: unsafe buffer access $flag
"@
  $r = Invoke-Count $log
  if ($r.Code -ne 0) { Write-Host $r.Out }
  function Test-Row([string]$module, [int[]]$cells) {
    return $r.Out -match ('(?m)^' + [regex]::Escape($module) + '\s+' + ($cells -join '\s+') + '\s*$')
  }
  Test-That 'a log is reduced and the tool exits 0' { $r.Code -eq 0 }
  Test-That 'a site''s kind follows the variable named above it, and a bare one is unnamed' { Test-Row 'core/bytes' @(7, 2, 1, 2, 1, 1) }
  Test-That 'a header two translation units report, by two spellings of its path, is one site' { Test-Row 'domain/grid' @(1, 0, 0, 0, 1, 0) }
  Test-That 'the sum leaves out tests, third-party and another warning''s notes' { Test-Row 'all' @(8, 2, 1, 2, 2, 1) }
  Test-That 'fewest first' { $r.Out.IndexOf('domain/grid ') -lt $r.Out.IndexOf('core/bytes ') }
  Test-That 'a module with a source compiled and no site, its includes'' neither, is at none, the module named bench too' { $r.Out.Contains('No site, and none in a header it includes (2): foundation/bench, domain/clean') }
  Test-That 'one whose source reads a site in another module''s header is held back by it' { $r.Out.Contains('No site, and held back by a header it includes (1): apps/tool (by domain/grid)') }
  Test-That 'a module of headers only is not called measured' { $r.Out.Contains('No site, and no source of its own (1): core/vocab') }
  Test-That 'a module the log never compiled is not called free of sites' { $r.Out.Contains('Not in the log (1): systems/late') }

  $r = Invoke-Count $log -Markdown
  Test-That 'the Markdown form has the row, the sum and the names as code' {
    $r.Code -eq 0 -and $r.Out.Contains('`apps/tool` (by `domain/grid`)') -and $r.Out.Contains('| `core/bytes` | 7 | 2 | 1 | 2 | 1 | 1 |') -and $r.Out.Contains('| **all** | 8 | 2 | 1 | 2 | 2 | 1 |')
  }

  # Without -fsafe-buffer-usage-suggestions Clang names no variable: the same places, unnamed.
  $plain = Set-File 'plain.log' @"
[1/1] Building CXX object core/bytes/CMakeFiles/engine_bytes.dir/src/bytes.cpp.o
../../core/bytes/src/bytes.cpp:11:3: warning: unsafe buffer access $flag
../../core/bytes/src/bytes.cpp:11:3: note: pass -fsafe-buffer-usage-suggestions to receive code hardening suggestions
../../core/bytes/src/bytes.cpp:12:3: warning: unsafe pointer arithmetic $flag
"@
  $r = Invoke-Count $plain
  Test-That 'a log without the naming flag counts its places as unnamed' { $r.Code -eq 0 -and (Test-Row 'core/bytes' @(2, 1, 0, 0, 1, 0)) }

  $broken = Set-File 'broken.log' "../../core/bytes/src/bytes.cpp:11:3: warning: unsafe buffer access $flag`n../../domain/grid/src/grid.cpp:1:1: fatal error: 'x.h' file not found`n"
  $r = Invoke-Count $broken
  Test-That 'a log with a compile error is refused, not half counted' { $r.Code -eq 1 -and $r.Out.Contains('1 compile error') }

  # A bare compiler run prints no line naming its source: the sites are there and nothing says what
  # was compiled, so the lists of modules without a site would be wrong without a word.
  $bare = Set-File 'bare.log' "../../core/bytes/src/bytes.cpp:11:3: warning: unsafe buffer access $flag`n"
  $r = Invoke-Count $bare
  Test-That 'a log that names no compiled source is refused, and prints no table' {
    $r.Code -eq 1 -and $r.Out.Contains('no "Building CXX object <output>" line') -and -not $r.Out.Contains('No site')
  }

  $quiet = Set-File 'quiet.log' "[1/1] Building CXX object domain/clean/CMakeFiles/engine_clean.dir/src/clean.cpp.o`n"
  $r = Invoke-Count $quiet
  Test-That 'a log with none of the warning is refused: the flag was not on' { $r.Code -eq 1 -and $r.Out.Contains('was the flag on?') }

  $r = Invoke-Count (Join-Path $root 'absent.log')
  Test-That 'no log is an error of its own' { $r.Code -eq 2 }
} finally {
  if ($KeepTemp) { Write-Host "kept $root" } else { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "unsafe-buffer-count: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "unsafe-buffer-count: $checks checks passed" -ForegroundColor Green
exit 0
