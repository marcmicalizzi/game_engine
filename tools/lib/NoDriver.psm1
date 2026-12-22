# A test run with no Vulkan driver to find and no GPU lock to ask for (`tools/dev.ps1 test
# -NoDriver`, and the off-configurations' pass under -SkipInvariantGpu; docs/ci/what-to-run.md,
# "The no-driver form"). Tested by tools/no-driver.Tests.ps1.
#
# Four variables, always together, and a fifth for -NoDriver alone. The loader's three point its driver search at a file that does
# not exist and add none, so every GPU case skips as on a hosted runner with no GPU. The fourth is
# the engine's own switch at 0 (docs/subsystems/gpu_lock.md): the test main sets it to 1 only when
# it is empty, and a process that has it at 1 still asks for the machine-wide lock before a Vulkan
# window appears, driver or none, so a run that hides the driver by hand and leaves the switch
# alone stands in the GPU's line for every windowed test, half an hour a test (batch 68, T177).
# The fifth, ENGINE_TEST_NO_DRIVER, is for CTest: the script it includes when it starts gives the
# `gpu` tests their chain's lock unless this is 1, so they do not take turns at a card none of them
# can open (roadmap T394; engine_write_gpu_chain_script, cmake/EngineTestDeal.cmake). It hides
# nothing by itself, so nothing but this function sets it, and the script does not believe it alone:
# it also wants VK_DRIVER_FILES at the missing file named below, by that file's name. The pass under
# -SkipInvariantGpu hides the driver and keeps its chains: at the merge gate it is not what the gate
# waits for, so more of its tests at once would cost memory beside two other suites and save nothing.

# A process variable set, or removed when the value is null. Not [Environment]::SetEnvironmentVariable
# with $null: PowerShell hands a .NET string parameter "" for $null, which leaves the variable
# present and empty where it was absent.
function Set-ProcessVariable([string]$Name, $Value) {
  if ($null -eq $Value) { Remove-Item -LiteralPath "Env:$Name" -ErrorAction SilentlyContinue }
  else { [Environment]::SetEnvironmentVariable($Name, [string]$Value) }
}

# Whether this is an elevated Windows process; false on every other system.
function Test-ElevatedProcess {
  if ([Environment]::OSVersion.Platform -ne 'Win32NT') { return $false }
  $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
  return ([Security.Principal.WindowsPrincipal]$identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

# The five, as name and value; a null value removes the variable.
function Get-NoDriverEnvironment([string]$BuildDir) {
  $none = Join-Path $BuildDir 'no-vulkan-driver.json'
  [ordered]@{
    VK_DRIVER_FILES           = $none
    VK_ICD_FILENAMES          = $none
    VK_ADD_DRIVER_FILES       = $null
    ENGINE_GPU_LOCK_ON_DEVICE = '0'
    ENGINE_TEST_NO_DRIVER     = '1'
  }
}

# Sets them in this process, where every process it starts from now on inherits them, and
# returns what they were, for Exit-NoDriver. With -When:$false it sets nothing and returns $null, so
# a caller passes its switch straight through and calls Exit-NoDriver in a finally either way.
# The fifth is set only for a caller that asks with -DropChains, and is removed for every other one,
# so a caller that says nothing holds its chains whatever its shell had. In an elevated Windows
# process it is removed too: the Vulkan loader ignores its driver variables there, so the run may
# open devices after all. -Elevated is asked of the system when it is not given, as the tests give it.
# In an elevated process it throws Get-NoDriverRefusal's line and sets nothing: every no-driver run
# passes through here, so none starts there. -Elevated is asked of the system when it is not given.
function Enter-NoDriver([string]$BuildDir, [bool]$When = $true, [bool]$DropChains = $false, [Nullable[bool]]$Elevated = $null) {
  if (-not $When) { return $null }
  $refused = Get-NoDriverRefusal -Elevated $Elevated
  if ($refused) { throw $refused }
  $hide = Get-NoDriverEnvironment $BuildDir
  if ($null -eq $Elevated) { $Elevated = Test-ElevatedProcess }
  if ($Elevated -or -not $DropChains) { $hide['ENGINE_TEST_NO_DRIVER'] = $null }
  $saved = [ordered]@{}
  foreach ($name in $hide.Keys) {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name)
    Set-ProcessVariable $name $hide[$name]
  }
  return $saved
}

# Puts back what Enter-NoDriver found (a variable that was absent is removed again); $null does
# nothing.
function Exit-NoDriver($Saved) {
  if ($null -eq $Saved) { return }
  foreach ($name in $Saved.Keys) { Set-ProcessVariable $name $Saved[$name] }
}

# Whether this is an elevated Windows process; false on every other system. It asks and changes
# nothing. An administrator's ordinary shell is not elevated (its token holds the group for denial
# only); an elevated one is, and so is every shell of an administrator where Windows filters no
# token, and LocalSystem. NetworkService and LocalService answer false. Elsewhere it is false for
# root's own shell in a container too, by the same note as below (SOURCE-OWED).
function Test-ElevatedProcess {
  if ([Environment]::OSVersion.Platform -ne 'Win32NT') { return $false }
  $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
  return ([Security.Principal.WindowsPrincipal]$identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

# Why a no-driver run may not start in this process, as one line, or '' when it may (roadmap T402).
# Every test it starts inherits the elevation, and there the Vulkan loader may not read the variables
# above: this project's note of 2026-12-22, from memory, neither measured nor cited (SOURCE-OWED: the
# loader's own documentation, to be read and cited in docs/ci/what-to-run.md). The drivers would then
# be found, the GPU cases would run where the run says they skip, and with the lock's switch at 0
# they would run beside whoever holds the card. A refusal is the cheap side of not knowing.
# -Elevated is the answer to use instead of asking, which is how the tests stand in for it.
function Get-NoDriverRefusal([Nullable[bool]]$Elevated = $null) {
  if ($null -eq $Elevated) { $Elevated = Test-ElevatedProcess }
  if (-not $Elevated) { return '' }
  return 'no-driver test run refused, nothing was run: this shell is elevated, where the Vulkan loader may not read the variables that hide its drivers, and the tests could then open the card without the GPU lock. Use an ordinary shell.'
}

Export-ModuleMember -Function Get-NoDriverEnvironment, Get-NoDriverRefusal, Enter-NoDriver, Exit-NoDriver
