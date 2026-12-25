#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/lib/NoDriver.psm1 and `tools/dev.ps1 test -NoDriver`. Runs under CTest as
  `tools.no_driver`.

.DESCRIPTION
  The no-driver form is what a change that needs no GPU is tested with, and a half-formed one
  stands in the machine-wide GPU lock's line for every windowed test (docs/ci/what-to-run.md, "The
  no-driver form"; roadmap T177). So: the five variables are set together and reach a child, they
  are put back as they were (a variable that was absent is absent again), nothing is set without
  the switch, and dev.ps1 uses the one function for both of its no-driver runs.

  And the GPU chains (roadmap T394): the script CTest includes when it starts gives each test
  labelled `gpu` its chain's lock in a run with a driver and in the -SkipInvariantGpu pass, and gives
  none in a -NoDriver run, every other lock the same in all. Over a tree written here that is read
  from CTest's own listing (`ctest --show-only=json-v1`), which is what a run will do. The
  configured tree -Tree names (CTest passes its own; without it those cases are skipped, and say so)
  is the one a run around this may be writing its log in, so no `ctest` is started there: its files
  are read by cmake/ReadCTestFiles.cmake (roadmap T403), which a case here holds to CTest's listing
  over the written tree. Nothing here runs a test, builds, or touches a GPU or the lock.

  And an elevated shell is refused (roadmap T402). No case needs one or asks for one: whether the
  process is elevated is given to the function, and to a copy of dev.ps1 in a scratch root by a
  stand-in for the question, so every case says the same in an ordinary shell and on a runner whose
  shell is elevated.

      pwsh tools/no-driver.Tests.ps1 [-Tree build/msvc-debug] [-CMakeExe <cmake>] [-CTestExe <ctest>]
#>
[CmdletBinding()]
param(
  [string]$Tree = '',
  [string]$CMakeExe = '',
  [string]$CTestExe = ''
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/NoDriver.psm1') -Force
if (-not $CMakeExe) { $CMakeExe = "$((Get-Command cmake -ErrorAction SilentlyContinue | Select-Object -First 1).Source)" }
if (-not $CTestExe) { $CTestExe = "$((Get-Command ctest -ErrorAction SilentlyContinue | Select-Object -First 1).Source)" }

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

$names = @('VK_DRIVER_FILES', 'VK_ICD_FILENAMES', 'VK_ADD_DRIVER_FILES', 'ENGINE_GPU_LOCK_ON_DEVICE', 'ENGINE_TEST_NO_DRIVER')
# A build directory that is only a name: nothing is written under it.
$buildDir = Join-Path $PSScriptRoot '../build/no-driver-tests-not-a-preset'
$pwsh = (Get-Process -Id $PID).Path

# What a process this one starts sees of the five: a name maps to its value, or to '<absent>'.
function Get-ChildView {
  $script = '$o = [ordered]@{}; foreach ($n in @(' + (($names | ForEach-Object { "'$_'" }) -join ',') +
            ')) { $v = [Environment]::GetEnvironmentVariable($n); $o[$n] = if ($null -eq $v) { ''<absent>'' } else { $v } }; $o | ConvertTo-Json -Compress'
  $r = Invoke-TestChild -Command $script -HostPath $pwsh -HostArguments '-NonInteractive'
  if ($r.Code -ne 0) { throw "the child exited $($r.Code)" }
  return ($r.Lines | ConvertFrom-Json -AsHashtable)
}

# One test of a tree: its name, its labels, the GPU chains' locks it holds, and its other locks as one
# string. A lock given twice, by the test's property and by the script, is held once, and the names are
# in one order whoever listed them.
function New-TestRow([string]$Name, [string[]]$Labels, [string[]]$Locks) {
  $held = @($Locks | Where-Object { $_ } | Sort-Object -Unique)
  [pscustomobject]@{
    Name = $Name
    Labels = @($Labels | Where-Object { $_ } | Sort-Object -Unique)
    Chains = @($held | Where-Object { $_ -like 'gpu_device*' })
    Others = @($held | Where-Object { $_ -notlike 'gpu_device*' }) -join ','
  }
}
# Every test of the tree under a directory as CTest reads it when it starts, by name. CTest inherits
# this process's variables, so what this process has set is the run being asked about. CTest opens a
# log in the directory for a listing too, so this is for the tree written here alone.
function Get-TestLocks([string]$Dir) {
  $text = (& $CTestExe --test-dir $Dir --show-only=json-v1) -join "`n"
  if ($LASTEXITCODE -ne 0) { throw "ctest --show-only=json-v1 over $Dir exited $LASTEXITCODE" }
  $rows = foreach ($t in @(($text | ConvertFrom-Json).tests)) {
    $labels = @(); $locks = @()
    foreach ($p in @($t.properties)) {
      if ($p.name -eq 'LABELS') { $labels = @($p.value) }
      if ($p.name -eq 'RESOURCE_LOCK') { $locks = @($p.value) }
    }
    New-TestRow $t.name $labels $locks
  }
  return @($rows | Sort-Object Name)
}
# The same without a `ctest`: the files CTest would read, evaluated under this process's variables by
# the reader the build.* checks share, a line a test.
function Get-TreeLocks([string]$Dir) {
  $reader = (Join-Path $PSScriptRoot '../cmake/ReadCTestFiles.cmake') -replace '\\', '/'
  $listing = "$scratch/listing.txt"
  [IO.File]::WriteAllText("$scratch/read.cmake", (@(
      'cmake_minimum_required(VERSION 3.28)', "include(`"$reader`")",
      'engine_read_ctest_files(tools.no_driver "${DIR}" _tests)', 'set(_text "")', 'foreach(_test IN LISTS _tests)',
      '  engine_ctest_property("${_test}" LABELS _labels)', '  engine_ctest_property("${_test}" RESOURCE_LOCK _locks)',
      '  string(APPEND _text "${_test}|${_labels}|${_locks}\n")', 'endforeach()', 'file(WRITE "${OUT}" "${_text}")') -join "`n") + "`n")
  Remove-Item -LiteralPath $listing -ErrorAction SilentlyContinue
  $said = & $CMakeExe "-DDIR=$($Dir -replace '\\', '/')" "-DOUT=$($listing -replace '\\', '/')" -P "$scratch/read.cmake" 2>&1 | Out-String
  if ($LASTEXITCODE -ne 0) { throw "reading the CTest files of $Dir exited ${LASTEXITCODE}: $said" }
  $rows = foreach ($line in [IO.File]::ReadAllLines($listing)) {
    $name, $labels, $locks = $line -split '\|'
    New-TestRow $name ($labels -split ';') ($locks -split ';')
  }
  return @($rows | Sort-Object Name)
}
# The same as one line a test, and the same without the chains, to compare two runs by.
function Format-Locks($rows) { (@($rows | ForEach-Object { "$($_.Name)=$($_.Others)+$($_.Chains -join ',')" }) -join ' ') }
function Format-OtherLocks($rows) { (@($rows | ForEach-Object { "$($_.Name)=$($_.Others)" }) -join ' ') }

$scratch = Join-Path ([IO.Path]::GetTempPath()) "engine-no-driver-$([guid]::NewGuid().ToString('N'))"

# This process's own values of the five, put back at the end whatever the cases did.
$original = @{}
foreach ($n in $names) { $original[$n] = [Environment]::GetEnvironmentVariable($n) }
try {
  # A known starting point: two of the five set to something else, three absent (the last too when
  # this script is itself a test of a -NoDriver run).
  Remove-Item -LiteralPath Env:ENGINE_TEST_NO_DRIVER -ErrorAction SilentlyContinue
  [Environment]::SetEnvironmentVariable('VK_DRIVER_FILES', 'C:\somewhere\a-real-driver.json')
  Remove-Item -LiteralPath Env:VK_ICD_FILENAMES -ErrorAction SilentlyContinue
  [Environment]::SetEnvironmentVariable('VK_ADD_DRIVER_FILES', 'C:\somewhere\an-added-driver.json')
  Remove-Item -LiteralPath Env:ENGINE_GPU_LOCK_ON_DEVICE -ErrorAction SilentlyContinue
  $before = Get-ChildView

  $hide = Get-NoDriverEnvironment $buildDir
  Test-That 'the form is five variables: the loader''s three, the lock''s switch and the chains''' {
    (@($hide.Keys) -join ',') -eq ($names -join ',') -and $hide.ENGINE_TEST_NO_DRIVER -eq '1'
  }
  Test-That 'the driver files name one file under the build directory, which does not exist' {
    $hide.VK_DRIVER_FILES -eq $hide.VK_ICD_FILENAMES -and
    $hide.VK_DRIVER_FILES.StartsWith($buildDir) -and -not (Test-Path -LiteralPath $hide.VK_DRIVER_FILES)
  }
  Test-That 'no driver is added and the switch is 0, the value the test main leaves alone' {
    $null -eq $hide.VK_ADD_DRIVER_FILES -and $hide.ENGINE_GPU_LOCK_ON_DEVICE -eq '0'
  }

  $none = Enter-NoDriver -BuildDir $buildDir -When $false
  Test-That 'without the switch nothing is set and nothing is returned' {
    $null -eq $none -and ((Get-ChildView | ConvertTo-Json -Compress) -eq ($before | ConvertTo-Json -Compress))
  }
  Exit-NoDriver $none
  Test-That 'putting back nothing changes nothing' {
    (Get-ChildView | ConvertTo-Json -Compress) -eq ($before | ConvertTo-Json -Compress)
  }

  # -Elevated is given in every entry here, so the cases say the same on a machine whose tests run
  # elevated.
  $saved = Enter-NoDriver -BuildDir $buildDir -DropChains $true -Elevated $false
  $inside = Get-ChildView
  Test-That 'with it, a child sees all five: the missing file twice, no added driver, the switch at 0, the chains'' at 1' {
    $inside.VK_DRIVER_FILES -eq $hide.VK_DRIVER_FILES -and $inside.VK_ICD_FILENAMES -eq $hide.VK_ICD_FILENAMES -and
    $inside.VK_ADD_DRIVER_FILES -eq '<absent>' -and $inside.ENGINE_GPU_LOCK_ON_DEVICE -eq '0' -and
    $inside.ENGINE_TEST_NO_DRIVER -eq '1'
  }

  # dev.ps1's -SkipInvariantGpu pass inside a -NoDriver run enters again and leaves again. Here it
  # does not ask to drop the chains, so the fifth is removed and has to come back.
  $inner = Enter-NoDriver -BuildDir $buildDir -Elevated $false
  Exit-NoDriver $inner
  Test-That 'a second entry inside the first puts back the first one''s state, not the caller''s' {
    (Get-ChildView | ConvertTo-Json -Compress) -eq ($inside | ConvertTo-Json -Compress)
  }

  Exit-NoDriver $saved
  $after = Get-ChildView
  Test-That 'afterwards each is as it was: values back, and the absent ones absent again' {
    ($after | ConvertTo-Json -Compress) -eq ($before | ConvertTo-Json -Compress) -and
    $after.VK_ICD_FILENAMES -eq '<absent>' -and $after.VK_DRIVER_FILES -eq 'C:\somewhere\a-real-driver.json' -and
    $after.ENGINE_TEST_NO_DRIVER -eq '<absent>'
  }

  # An elevated process, whose loader ignores its variables (roadmap T402): refused by the one function every no-driver run passes.
  $line = Get-NoDriverRefusal -Elevated $true
  Test-That 'an elevated process is refused in one line that says why and names an ordinary shell' {
    $line -match 'refused' -and $line -match 'elevated' -and $line -match 'Use an ordinary shell\.$' -and $line -notmatch '[\r\n]'
  }
  Test-That 'an ordinary one is not refused' { '' -eq (Get-NoDriverRefusal -Elevated $false) }
  Test-That 'asked of the system, the answer is one of the two, whatever this shell is' { (Get-NoDriverRefusal) -in @('', $line) }
  foreach ($drop in $false, $true) {
    $threw = ''
    try { Exit-NoDriver (Enter-NoDriver -BuildDir $buildDir -DropChains $drop -Elevated $true) } catch { $threw = $_.Exception.Message }
    Test-That "Enter-NoDriver throws that line there and has set none of the five, $($drop ? 'asked to drop the chains' : 'asked to keep the chains')" {
      $threw -eq $line -and (Get-ChildView | ConvertTo-Json -Compress) -eq ($before | ConvertTo-Json -Compress)
    }
  }
  Test-That 'without the switch an elevated process is as any other' {
    $null -eq (Enter-NoDriver -BuildDir $buildDir -When $false -Elevated $true)
  }

  # dev.ps1 itself, copied with its library into a scratch root whose copy of the module answers that
  # the process is elevated. PATH is pwsh's own directory, so on Windows a run that is not refused
  # stops at the first tool it wants; nothing is there to configure or build either way.
  $devRoot = Join-Path ([IO.Path]::GetTempPath()) "engine-no-driver-elevated-$([guid]::NewGuid().ToString('N'))"
  $devEnv = @{ PATH = (Split-Path -Parent $pwsh); VSCMD_VER = 'stub'; ENGINE_CCACHE = '0'; ENGINE_SHADER_CACHE = '0' }
  $devSaved = @{}
  try {
    [void](New-Item -ItemType Directory -Force -Path (Join-Path $devRoot 'tools'), (Join-Path $devRoot 'build/stub-off'), (Join-Path $devRoot 'build/stub-on'))
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'dev.ps1') -Destination (Join-Path $devRoot 'tools/dev.ps1')
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'lib') -Destination (Join-Path $devRoot 'tools/lib') -Recurse
    [IO.File]::WriteAllText((Join-Path $devRoot 'build/stub-off/modules.json'), '{"minimal": true, "disabled_capabilities": [], "modules": []}')
    [IO.File]::WriteAllText((Join-Path $devRoot 'build/stub-on/modules.json'), '{"minimal": false, "disabled_capabilities": [], "modules": []}')
    # The stand-in is the last definition before the export, so it is the one the module calls.
    $copy = Join-Path $devRoot 'tools/lib/NoDriver.psm1'
    $text = [IO.File]::ReadAllText($copy)
    $export = 'Export-ModuleMember -Function'
    Test-That 'the module has one export line to put the stand-in before' { $text.Split($export).Count -eq 2 }
    [IO.File]::WriteAllText($copy, $text.Replace($export, "function Test-ElevatedProcess { return `$true }`n$export"))
    foreach ($k in $devEnv.Keys) { $devSaved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $devEnv[$k]) }

    function Invoke-ElevatedDev([string[]]$devArgs) {
      $r = Invoke-TestChild -Script (Join-Path $devRoot 'tools/dev.ps1') -Arguments (@('test') + $devArgs) -HostPath $pwsh -HostArguments '-NonInteractive'
      [pscustomobject]@{ Code = $r.Code; Lines = $r.AllLines }
    }
    $r = Invoke-ElevatedDev @('-Preset', 'stub-none', '-NoDriver')
    # The build directory is not made either: a refused run is no run, so nothing records one.
    Test-That 'dev.ps1 test -NoDriver in an elevated shell: that line alone and exit 2, before the build' {
      $r.Code -eq 2 -and ($r.Lines -join '|') -eq $line -and -not (Test-Path -LiteralPath (Join-Path $devRoot 'build/stub-none'))
    }
    $r = Invoke-ElevatedDev @('-Preset', 'stub-off', '-SkipInvariantGpu')
    Test-That 'and -SkipInvariantGpu in an off-configuration, whose first pass has no driver, the same' {
      $r.Code -eq 2 -and ($r.Lines -join '|') -eq $line
    }
    $r = Invoke-ElevatedDev @('-Preset', 'stub-on', '-SkipInvariantGpu')
    Test-That 'but not in an all-on one, where the switch changes nothing: it goes on, to the tools this root lacks' {
      $r.Code -eq 1 -and ($r.Lines -join '|') -notmatch 'refused, nothing was run'
    }
  }
  finally {
    foreach ($k in $devSaved.Keys) {
      if ($null -eq $devSaved[$k]) { Remove-Item -LiteralPath "Env:$k" -ErrorAction SilentlyContinue }
      else { [Environment]::SetEnvironmentVariable($k, $devSaved[$k]) }
    }
    Remove-Item -LiteralPath $devRoot -Recurse -Force -ErrorAction SilentlyContinue
  }

  # dev.ps1 itself: one function for both no-driver runs, the author's put back in a finally.
  $dev = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'dev.ps1')
  Test-That 'dev.ps1 test passes its switch to Enter-NoDriver and puts it back in a finally' {
    $dev -match 'Enter-NoDriver -BuildDir \$BuildDir -When \(\[bool\]\$NoDriver\) -DropChains \$true\r?\n' -and
    $dev -match 'finally \{ Exit-NoDriver \$noDriverSaved \}'
  }
  Test-That 'the -SkipInvariantGpu pass uses the same function, drops the chains only under -NoDriver, and spells none of the five itself' {
    $dev -match 'Enter-NoDriver -BuildDir \$BuildDir -DropChains \(\[bool\]\$NoDriver\)\r?\n' -and -not ($dev -match 'VK_DRIVER_FILES|ENGINE_GPU_LOCK_ON_DEVICE|ENGINE_TEST_NO_DRIVER')
  }
  $r = Invoke-TestChild -Script (Join-Path $PSScriptRoot 'dev.ps1') -Arguments @('lint', '-NoDriver') -HostPath $pwsh -HostArguments '-NonInteractive'
  $out = $r.Out
  $code = $r.Code
  Test-That 'dev.ps1 refuses -NoDriver on anything but a test run, before it does anything' {
    $code -ne 0 -and $out -match "-NoDriver is a test run's switch"
  }

  # ---- the GPU chains' locks (roadmap T394). The configure's own writer, run in script mode, and a
  # tree in CTest's own form: one `gpu` test in the top directory, a windowed one and a CPU one in a
  # directory under it, and the script included from the last directory, as cmake/gpu_chains has it.
  if (-not ($CMakeExe -and $CTestExe)) {
    if ($Tree) { Test-That 'cmake and ctest are there to read the chains with' { $false } }
    else { Write-Host '  skipped: the GPU chains'' locks (no cmake and ctest on PATH; -CMakeExe, -CTestExe)' }
  } else {
    foreach ($d in $scratch, "$scratch/apps", "$scratch/gpu_chains") { New-Item -ItemType Directory -Force -Path $d | Out-Null }
    $repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path -replace '\\', '/'
    $at = $scratch -replace '\\', '/'
    $write = {
      param([string]$entries)
      [IO.File]::WriteAllText("$scratch/write.cmake", "include(`"$repo/cmake/EngineTestDeal.cmake`")`nengine_write_gpu_chain_script(`"$at/gpu-chains.cmake`" `"$entries`")`n")
      $said = & $CMakeExe -P "$scratch/write.cmake" 2>&1 | Out-String
      [pscustomobject]@{ Code = $LASTEXITCODE; Out = ($said -replace '\s+', ' ') }
    }
    $none = & $write ''
    Test-That 'with no gpu test the script is still written, and names none' {
      $none.Code -eq 0 -and -not [IO.File]::ReadAllText("$scratch/gpu-chains.cmake").Contains('set_tests_properties')
    }
    $bad = & $write 'renderer.1'
    Test-That 'an entry that names no lock is refused, by its text' { $bad.Code -ne 0 -and $bad.Out.Contains("'renderer.1' is not") }
    $good = & $write 'renderer.1=gpu_device.1;engine_view.1=e2e_apps,gpu_device.2'
    $text = [IO.File]::ReadAllText("$scratch/gpu-chains.cmake")
    Test-That 'the script gives every lock a test holds with a driver, unless the run was given none' {
      $good.Code -eq 0 -and $text.Contains('if(NOT ("$ENV{ENGINE_TEST_NO_DRIVER}" STREQUAL "1"') -and
      $text.Contains('AND "$ENV{VK_DRIVER_FILES}" MATCHES "no-vulkan-driver[.]json$"') -and
      $text.Contains('AND NOT EXISTS "$ENV{VK_DRIVER_FILES}"))') -and
      $text.Contains('set_tests_properties([=[renderer.1]=] PROPERTIES RESOURCE_LOCK "gpu_device.1")') -and
      $text.Contains('set_tests_properties([=[engine_view.1]=] PROPERTIES RESOURCE_LOCK "e2e_apps;gpu_device.2")')
    }

    # A command that exists, so the listing has nothing to say about it; it is listed and never run.
    $cmd = "`"$($CMakeExe -replace '\\', '/')`" `"-E`" `"true`""
    [IO.File]::WriteAllText("$scratch/CTestTestfile.cmake", (@(
        "add_test([=[renderer.1]=] $cmd)",'set_tests_properties([=[renderer.1]=] PROPERTIES  LABELS "unit;gpu")',
        'subdirs("apps")', 'subdirs("gpu_chains")') -join "`n") + "`n")
    [IO.File]::WriteAllText("$scratch/apps/CTestTestfile.cmake", (@(
        "add_test([=[engine_view.1]=] $cmd)",'set_tests_properties([=[engine_view.1]=] PROPERTIES  LABELS "e2e;desktop;gpu" RESOURCE_LOCK "e2e_apps")',
        "add_test([=[flora]=] $cmd)",'set_tests_properties([=[flora]=] PROPERTIES  LABELS "unit")') -join "`n") + "`n")
    [IO.File]::WriteAllText("$scratch/gpu_chains/CTestTestfile.cmake", "include(`"$at/gpu-chains.cmake`")`n")

    # Before the first listing, so that a log directory here could only be the reader's.
    $script:read = @()
    Test-That 'the tree''s files read without a ctest show both chains'' locks, and no log is opened there' {
      $script:read = Get-TreeLocks $scratch
      (Format-Locks $script:read) -eq 'engine_view.1=e2e_apps+gpu_device.2 flora=+ renderer.1=+gpu_device.1' -and
      -not (Test-Path -LiteralPath "$scratch/Testing")
    }
    $script:rows = @()
    Test-That 'CTest reads both chains'' locks into a run with a driver, whatever directory a test is in' {
      $script:rows = Get-TestLocks $scratch
      (Format-Locks $script:rows) -eq 'engine_view.1=e2e_apps+gpu_device.2 flora=+ renderer.1=+gpu_device.1'
    }
    Write-Host "       $(Format-Locks $script:rows)"
    $saved = Enter-NoDriver -BuildDir $buildDir -DropChains $true -Elevated $false
    try {
      Test-That 'and none into a no-driver run, the window''s lock kept' {
        $script:rows = Get-TestLocks $scratch
        (Format-Locks $script:rows) -eq 'engine_view.1=e2e_apps+ flora=+ renderer.1=+'
      }
      Test-That 'and the files read without a ctest say what CTest''s listing says, labels too, in both runs' {
        $noDriver = Get-TreeLocks $scratch
        (Format-Locks $noDriver) -eq (Format-Locks $script:rows) -and
        (@($noDriver | ForEach-Object { $_.Labels -join ';' }) -join ' ') -eq (@($script:rows | ForEach-Object { $_.Labels -join ';' }) -join ' ') -and
        (@($script:read | ForEach-Object { $_.Labels -join ';' }) -join ' ') -eq 'desktop;e2e;gpu unit gpu;unit'
      }
    }
    finally { Exit-NoDriver $saved }
    Write-Host "       $(Format-Locks $script:rows)"
    # Neither half of the form drops the chains by itself: here VK_DRIVER_FILES names another file.
    Test-That 'the chains'' variable alone, left in a shell whose loader still has its drivers, leaves the chains held' {
      [Environment]::SetEnvironmentVariable('ENGINE_TEST_NO_DRIVER', '1')
      try { (Format-Locks (Get-TestLocks $scratch)) -eq 'engine_view.1=e2e_apps+gpu_device.2 flora=+ renderer.1=+gpu_device.1' }
      finally { Remove-Item -LiteralPath Env:ENGINE_TEST_NO_DRIVER -ErrorAction SilentlyContinue }
    }
    # The -SkipInvariantGpu pass's environment, as dev.ps1 enters it without -NoDriver, and entered
    # from a shell that had the variable: the driver is hidden and both chains stay.
    [Environment]::SetEnvironmentVariable('ENGINE_TEST_NO_DRIVER', '1')
    $saved = Enter-NoDriver -BuildDir $buildDir -DropChains $false -Elevated $false
    try {
      Test-That 'the -SkipInvariantGpu pass hides the driver and holds both chains, whatever its shell had' {
        $env:VK_DRIVER_FILES -eq $hide.VK_DRIVER_FILES -and
        (Format-Locks (Get-TestLocks $scratch)) -eq 'engine_view.1=e2e_apps+gpu_device.2 flora=+ renderer.1=+gpu_device.1'
      }
    }
    finally {
      Exit-NoDriver $saved
      Remove-Item -LiteralPath Env:ENGINE_TEST_NO_DRIVER -ErrorAction SilentlyContinue
    }

    # The configured tree: what this build's own CTest files say, both ways.
    if (-not $Tree) { Write-Host '  skipped: no configured tree named (-Tree; CTest passes its own)' }
    else {
      $script:with = @(); $script:without = @()
      Test-That 'this tree lists its tests with a driver, and gpu tests among them' {
        $script:with = Get-TreeLocks $Tree
        @($script:with | Where-Object { $_.Labels -contains 'gpu' }).Count -gt 0
      }
      $saved = Enter-NoDriver -BuildDir $buildDir -DropChains $true -Elevated $false
      try { Test-That 'and without one' { $script:without = Get-TreeLocks $Tree; $script:without.Count -gt 0 } }
      finally { Exit-NoDriver $saved }
      $saved = Enter-NoDriver -BuildDir $buildDir -DropChains $false -Elevated $false
      try {
        Test-That 'and in the -SkipInvariantGpu pass every test of this tree holds what it holds with a driver' {
          $script:with.Count -gt 0 -and (Format-Locks (Get-TreeLocks $Tree)) -eq (Format-Locks $script:with)
        }
      }
      finally { Exit-NoDriver $saved }
      $gpu = @($script:with | Where-Object { $_.Labels -contains 'gpu' })
      $wrong = @($gpu | Where-Object { $_.Chains.Count -ne 1 }) + @($script:with | Where-Object { $_.Labels -notcontains 'gpu' -and $_.Chains.Count -gt 0 })
      foreach ($r in $wrong) { Write-Host "       $($r.Name) holds '$($r.Chains -join ',')'" }
      Test-That "with a driver each of the $($gpu.Count) gpu tests holds one chain, and no other test holds any" { $gpu.Count -gt 0 -and $wrong.Count -eq 0 }
      $held = @($script:without | Where-Object { $_.Chains.Count -gt 0 })
      foreach ($r in $held) { Write-Host "       $($r.Name) still holds '$($r.Chains -join ',')'" }
      Test-That 'with none no test holds a chain' { $script:without.Count -gt 0 -and $held.Count -eq 0 }
      Test-That 'the tests are the same and every other lock is the same, with a driver and without' {
        $script:with.Count -gt 0 -and (Format-OtherLocks $script:with) -eq (Format-OtherLocks $script:without)
      }
      Test-That 'every windowed test keeps the desktop''s lock without a driver' {
        @($script:without | Where-Object { $_.Labels -contains 'desktop' -and ($_.Others -split ',') -notcontains 'e2e_apps' }).Count -eq 0
      }
    }
  }
  Test-That 'no child was lost after the last check above' { $true }
}
finally {
  Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
  foreach ($n in $names) { if ($null -eq $original[$n]) { Remove-Item -LiteralPath "Env:$n" -ErrorAction SilentlyContinue } else { [Environment]::SetEnvironmentVariable($n, $original[$n]) } }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
