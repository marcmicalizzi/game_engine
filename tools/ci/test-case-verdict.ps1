#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Which tests of a CTest log ran the case ENGINE_TEST_CASE names: exit 0 when any did, 1 when none.

.DESCRIPTION
      pwsh tools/ci/test-case-verdict.ps1 -Log <build>/Testing/Temporary/LastTest.log

  The step after `ctest` in the container of `tools/linux-build.ps1 -Test -Case` (roadmap T524;
  docs/ci/one-case.md, "A pattern that matches nothing is a failure"), where the log is in a volume
  the host does not read. The rule and the lines are tools/lib/TestCase.psm1's, as they are for
  `tools/dev.ps1 test -Case`. The pattern comes by the variable the tests read it from, so what is
  told is what they were asked.
#>
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Log)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot '../lib/TestCase.psm1') -Force
if (-not $env:ENGINE_TEST_CASE) { Write-Host 'test-case: ENGINE_TEST_CASE is not set, so no case was asked for'; exit 1 }
$verdict = Get-TestCaseVerdict -Log $Log -Pattern $env:ENGINE_TEST_CASE
$verdict.Lines | ForEach-Object { Write-Host $_ }
if ($verdict.Ok) { exit 0 }
exit 1
