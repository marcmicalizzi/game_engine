#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/ci/annotate-failure.ps1 over logs written here. Runs under CTest as
  `tools.annotate_failure`: no build, no network.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot 'annotate-failure.ps1'
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0

# A failed check prints what the script said (docs/ci/tool-output.md): a container's log is all that
# is left of its run. Behind `said:`, since a hosted runner obeys a line that starts with `::error`.
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false }
  if ($ok) { Write-Host "  ok   $what"; return }
  Write-Host "  FAIL $what" -ForegroundColor Red
  foreach ($line in $out) { Write-Host "       said: $line" }
  $failures.Add($what)
}

$log = [System.IO.Path]::GetTempFileName()
$code = -1
# What the script says; its exit code is left in $code. Set to 99 first, so a script that ends
# without one is not read as the 0 of whatever ran before it.
function Invoke-Script([hashtable]$arguments) {
  $global:LASTEXITCODE = 99
  @(& $script -Job 'job-x' @arguments)
  $script:code = $global:LASTEXITCODE
}
function Invoke-On([string]$kind, [string]$text, [int]$max = 8) {
  [System.IO.File]::WriteAllText($log, $text)
  Invoke-Script @{ Kind = $kind; Log = $log; Max = $max }
}

try {
  Write-Host 'annotate-failure tests'

  # --- a build -------------------------------------------------------------------------------------
  $build = @'
[1/9] Building CXX object a.dir\a.cpp.obj
[2/9] Building CXX object b.dir\b.cpp.obj
FAILED: [code=2] b.dir/b.cpp.obj b.dir/b.pdb
cl.exe /nologo /WX -c b.cpp
b.cpp(12): error C2220: the following warning is treated as an error
b.cpp(12): warning C4702: unreachable code, 100% of it
[3/9] Building CXX object c.dir\c.cpp.obj
[4/9] slangc: d.slang
FAILED: d.spv
shader-meter.exe slangc.exe d.slang
it went away
[5/9] slangc: e.slang
FAILED: [code=1] shaders\e.spv
slangc.exe e.slang
e.slang(3): error 30015: undefined identifier 'x'.
ninja: build stopped: cannot make progress due to errors.
'@
  $out = @(Invoke-On 'build' $build)
  Test-That 'one summary and one annotation a failed step' { $out.Count -eq 4 -and @($out | Where-Object { $_ -like '::error title=*' }).Count -eq 4 }
  Test-That 'the summary counts and names every one' { $out[0] -like '*title=job-x build%3A 3 failed::*' -and $out[0] -like '*b.dir/b.cpp.obj (exit 2)*' -and $out[0] -like '*d.spv (failed)*' }
  Test-That 'the summary ends in the machine' { $out[0] -like '*processors*' }
  Test-That 'a compiler error is quoted and the command is not' { $out[1] -like '*error C2220*' -and $out[1] -notlike '*nologo*' }
  Test-That 'the warning behind C2220 is quoted, its per cent sign escaped' { $out[1] -like '*warning C4702*100%25 of it*' }
  Test-That 'a step with no error line gives its own words' { $out[2] -like '*it went away*' -and $out[2] -notlike '*slangc*' }
  Test-That 'a path with a backslash is a name, and an error with a bare number an error' { $out[3] -like '*title=job-x%3A shaders\e.spv::*' -and $out[3] -like '*error 30015*' -and $out[3] -notlike '*ninja*' }
  Test-That 'every annotation is one line' { @($out | Where-Object { $_ -match "[\r\n]" }).Count -eq 0 }
  # The step before the configure runs this script in a green job: any other code would turn it red.
  Test-That 'a failed build read, it exits 0' { $code -eq 0 }
  $out = @(Invoke-On 'build' $build 1)
  Test-That '-Max bounds the details and not the summary' { $out.Count -eq 2 -and $out[0] -like '*d.spv*' }

  # The runner cuts a message at 4,096 characters: what is cut has to be this script's choice.
  $long = "[1/2] Linking`nFAILED: [code=1] big.exe`nlink.exe`nbig.obj : error LNK2019: " + ('x' * 9000) + "`n"
  $out = @(Invoke-On 'build' $long)
  Test-That 'a very long line is cut, its start kept' { $out.Count -eq 2 -and $out[1] -like '*error LNK2019*' -and $out[1].Length -lt 600 }
  $many = -join (1..300 | ForEach-Object { "FAILED: [code=1] some/long/directory/name/CMakeFiles/target.dir/src/file_$_.cpp.obj`ncl.exe`nx.cpp(1): error C1000: no`n" })
  $out = @(Invoke-On 'build' $many)
  Test-That 'three hundred failures: a summary that fits, says how many more, and keeps the machine' {
    $message = ($out[0] -replace '^::error title=[^:]*::', '').Replace('%0A', "`n")
    $out.Count -eq 9 -and $out[0] -like '*300 failed*' -and $message.Length -le 4096 -and $message -match '\.\.\. and (\d+) more' -and
      [int]$Matches[1] + @($message -split "`n" | Where-Object { $_ -like 'some/long*' }).Count -eq 300 -and $message -like '*processors*'
  }

  # --- a suite -------------------------------------------------------------------------------------
  $test = @'
      Start  1: base
 1/5 Test  #1: base .............................   Passed    0.05 sec
      Start  2: texture
 2/5 Test  #2: texture ..........................***Failed    1.25 sec
==12==ERROR: AddressSanitizer: heap-use-after-free on address 0x1
    #0 0x1 in f
SUMMARY: AddressSanitizer: heap-use-after-free t.cpp:370 in f
      Start  3: water
 3/5 Test  #3: water ............................***Timeout 600.07 sec
[doctest] doctest version is "2.4.11"
12.500000 s: water: the last case it finished
      Start  4: views
 4/5 Test  #4: views ............................***Failed    9.00 sec
===============================================================================
..\tests\a_tests.cpp(10):
TEST CASE:  a case that passed and said something

..\tests\a_tests.cpp(12): MESSAGE: 0.5 px

===============================================================================
..\tests\b_tests.cpp(20):
TEST CASE:  the case that failed

..\tests\b_tests.cpp(25): ERROR: CHECK( a >= b ) is NOT correct!
  values: CHECK( 117.71 >= 123.457 )

      Start  5: crash
 5/5 Test  #5: crash ............................***Exit code 0xc0000409
   0.02 sec
[engine] assertion failed: size_ > 0
  back() of an empty vector

20% tests passed, 4 tests failed out of 5

The following tests FAILED:
	  2 - texture (Failed)                                 unit texture
	  3 - water (Timeout)                                  unit water
	  4 - views (Failed)                                   e2e
	  5 - crash (Exit code 0xc0000409
)
Errors while running CTest
'@
  $out = @(Invoke-On 'test' $test)
  Test-That 'every failed test is counted, a crash among them' { $out.Count -eq 5 -and $out[0] -like '*title=job-x test%3A 4 failed::*' }
  Test-That 'the summary tells a timeout from a failure, with seconds' { $out[0] -like '*texture (Failed after 1.25 s)*' -and $out[0] -like '*water (Timeout after 600.07 s)*' }
  Test-That 'a crash whose reason breaks its line keeps its code and its seconds' { $out[0] -like '*crash (Exit code 0xc0000409 after 0.02 s)*' -and $out[4] -like '*assertion failed: size_ > 0*' }
  Test-That 'a sanitizer report is quoted by its headline' { $out[1] -like '*heap-use-after-free on address*' -and $out[1] -like '*t.cpp:370*' }
  Test-That 'a timeout with no error gives its last words' { $out[2] -like '*the last case it finished*' }
  Test-That 'a failed check comes with its case and its values' { $out[3] -like '*TEST CASE:  the case that failed*CHECK( a >= b )*values: CHECK( 117.71*' }
  Test-That 'a case that only printed a message is not quoted' { $out[3] -notlike '*said something*' }
  Test-That 'a passing test is not named' { @($out | Where-Object { $_ -match '\bbase\b' }).Count -eq 0 }
  Test-That 'a failed suite read, it exits 0' { $code -eq 0 }

  # A test that dies of a fault prints the engine's lines on stderr (docs/subsystems/platform.md, "What
  # a dying test prints"): beside its case's, or alone when the fault came outside every case.
  $fault = @'
      Start  1: inside
 1/2 Test  #1: inside ...........................***Failed    0.20 sec
engine-test: the case that was running: "the case that died" at c_tests.cpp:30
engine: fatal: access violation reading 0x10 at c.exe+0x1 in thread 7 (main); passed on; stack: c.exe+0x2
TEST CASE:  the case that died
c_tests.cpp(30): FATAL ERROR: test case CRASHED: SIGSEGV - Segmentation violation signal
      Start  2: outside
 2/2 Test  #2: outside ..........................***Exit code 0xc0000005
   0.10 sec
TEST CASE:  a case that passed and said something
d_tests.cpp(12): MESSAGE: 0.5 px
engine: fatal: access violation writing 0x20 at d.exe+0x3 in thread 9 (main); exit code 0xc0000005; stack: d.exe+0x4
[doctest] Status: SUCCESS!

The following tests FAILED:
	  1 - inside (Failed)                                  unit
	  2 - outside (Exit code 0xc0000005
)
Errors while running CTest
'@
  $out = @(Invoke-On 'test' $fault)
  Test-That 'a fault in a case gives its two lines and doctest''s' { $out.Count -eq 3 -and $out[1] -like '*the case that was running: "the case that died"*reading 0x10 at c.exe*test case CRASHED*' }
  Test-That 'a fault outside every case shows, and not under a case that passed' { $out[2] -like '*writing 0x20 at d.exe*' -and $out[2] -notlike '*said something*' }

  # A test that starts children which die on purpose quotes nine of their faults, then a check of it
  # fails, and then it dies itself.
  $quoted = -join (1..9 | ForEach-Object { "engine: fatal: access violation writing 0x$_ at child.exe+0x$_; passed on`n" })
  $out = @(Invoke-On 'test' (@'
      Start  1: parent
 1/1 Test  #1: parent ...........................***Failed    0.20 sec
{0}TEST CASE:  the case that failed
e_tests.cpp(5): ERROR: CHECK( a == b ) is NOT correct!
engine-test: the case that was running: "the case that died" at e_tests.cpp:9
engine: fatal: access violation reading 0x10 at parent.exe+0x1; passed on

The following tests FAILED:
	  1 - parent (Failed)                                  unit
Errors while running CTest
'@ -f $quoted))
  Test-That 'quoted faults push out neither a failed check nor the test''s own fault' {
    $out.Count -eq 2 -and $out[1] -like '*the case that failed*CHECK( a == b )*' -and $out[1] -like '*"the case that died"*reading 0x10 at parent.exe*' -and $out[1] -notlike '*child.exe*'
  }

  # --- what is left --------------------------------------------------------------------------------
  $escape = [char]27
  $out = @(Invoke-On 'build' "The runner ${escape}[31mlost${escape}[0m its way`n")
  Test-That 'a log that names nothing still says its last lines, without their colours' { $out.Count -eq 1 -and $out[0] -like '::error*The runner lost its way*' }
  $out = @(Invoke-On 'test' '')
  Test-That 'an empty log is an annotation, not a crash' { $out.Count -eq 1 -and $out[0] -like '::error*names no step or test*' }
  Test-That 'an empty log, it exits 0' { $code -eq 0 }
  $out = @(Invoke-Script @{ Kind = 'test'; Log = "$log.none" })
  Test-That 'a missing log is a warning, not a crash, and exits 0' { $out.Count -eq 1 -and $out[0] -like '::warning*no log to read*' -and $code -eq 0 }
  # A fault of its own: a directory is there to be found and cannot be read as a file.
  $out = @(Invoke-Script @{ Kind = 'build'; Log = $PSScriptRoot })
  Test-That 'a fault of its own is one warning, and exits 0' { $out.Count -eq 1 -and $out[0] -like '::warning title=job-x build::*could not read this*' -and $code -eq 0 }
  $out = @(Invoke-Script @{ Kind = 'facts' })
  Test-That 'the facts are a notice, and exit 0' { $out.Count -eq 1 -and $out[0] -like '::notice title=job-x runner::*processors*' -and $code -eq 0 }
} finally {
  Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue
}

Write-Host "$checks checks, $($failures.Count) failed"
if ($failures.Count) { exit 1 }
exit 0
