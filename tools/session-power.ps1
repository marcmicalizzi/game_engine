#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Runs an engine-view session with the card's watts sampled beside it, and writes the watts over the
  session's own frames into the report's folder (roadmap T373; docs/subsystems/bench.md, "The
  card's watts beside a window session").

.DESCRIPTION
  A walk in a window is started by a game's own launcher, and a flight's sampler
  (tools/lib/BoardPower.psm1, T257) sat only beside tools/flythrough.ps1 and tools/frame-budget.ps1,
  so a session's report carried no watts. This tool starts that sampler (`nvidia-smi`, read-only,
  no elevated counter, no library, nothing in the frame loop), runs the command it is given and
  waits for it, stops the sampler in a `finally`, and reduces the samples over the windows the
  session's report names (`measured`, report version 5: one window, the live or replayed frames on
  the wall clock), or the report's summary's where the report names none (an offscreen flight's
  repeats). It writes, beside the report:

      <stem>.power.csv   the sampler's lines (and .err, .offset), as a flight's
      <stem>.power.json  { format, version, report, exit_code, windows, frames, board_power }

  `frames` is the report's own (median, p95, p99, worst, count), so the watts stand beside the frame
  times they were drawn over; `board_power` is absent with a reason where nothing reads (no
  nvidia-smi, ENGINE_BOARD_POWER=0, no card, a report naming no window, no sample inside one). The
  report itself is never touched: a session run without this tool writes what it wrote.

  The command must write a report: with no `--report` among its arguments the tool adds
  `--report <Report>`, two arguments, the one spelling engine-view reads (its flag table takes no
  `--report=<file>`, so an argument spelt that way is refused rather than passed on); with one, it
  must name `-Report`'s file. A relative `-Report` or `--report` is read against PowerShell's
  current location (`$PWD`), which is the directory the command is started in and so where it
  writes its report, never against the process's own directory, which `Set-Location` does not move.
  The arguments are an array, so the tool is called with `&` from a script, never through
  `pwsh -File` (which reads `--report` as `-Report`):

      & tools/session-power.ps1 -Report <dir>/report.json -Command <engine-view> -ArgumentList @(<its arguments>)

  Exit codes: the command's own; or 2, the tool refused and started no sampler or a sampler it has
  stopped, saying why on stderr (a `--report` naming another file or spelt `--report=`, a command
  that is not found or is not a program or script, a command that could not be started).

  On Windows the sampler is held by a kill-on-close job object (tools/lib/BoardPower.psm1), so a
  tool that is closed, crashes or is killed takes it with it. On Linux there is no job object and
  the `finally` alone stops it: a tool ended by a signal there (SIGKILL, or a SIGTERM PowerShell
  does not turn into its `finally`) leaves `nvidia-smi` sampling until it is ended by hand.

  A game's launcher calls it from the SDK's tools/ (tools/export-game-sdk.ps1 copies it with
  tools/lib/BoardPower.psm1).
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Report,
  [Parameter(Mandatory)][string]$Command,
  [string[]]$ArgumentList = @()
)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/BoardPower.psm1') -Force

function Write-Refusal([string]$why) {
  # stderr, so a launcher reading the session's stdout does not take the reason for the session's.
  [Console]::Error.WriteLine("session-power: $why; refused")
}
# Against `$PWD`, where the command will run (T373 review, c3): [IO.Path]::GetFullPath reads the
# process's directory, which `Set-Location` does not move.
function Resolve-Here([string]$path) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($path) }

$reportPath = Resolve-Here $Report
$argv = @($ArgumentList)
if (@($argv | Where-Object { "$_" -like '--report=*' }).Count -gt 0) {
  Write-Refusal 'engine-view reads --report <file>, two arguments, and no --report=<file>'
  exit 2
}
$named = [Array]::IndexOf([string[]]$argv, '--report')
if ($named -ge 0) {
  if ($named + 1 -ge $argv.Count -or (Resolve-Here $argv[$named + 1]) -ne $reportPath) {
    Write-Output "session-power: the command's --report is not -Report's file ($reportPath); refused"
    exit 2
  }
} else {
  $argv += @('--report', $reportPath)
}
# The command is found before the sampler starts, so a name that is no program leaves nothing
# running (T373 review, c2). Only a program or a script: `&` on a document opens it in its viewer.
$found = Get-Command -Name $Command -CommandType Application, ExternalScript -ErrorAction SilentlyContinue | Select-Object -First 1
$isWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
if ($null -ne $found -and $found.CommandType -eq 'Application' -and $isWin) {
  $extensions = @("$env:PATHEXT" -split ';' | Where-Object { $_ } | ForEach-Object { $_.ToLowerInvariant() })
  if ($extensions.Count -eq 0) { $extensions = @('.exe', '.com', '.bat', '.cmd') }
  if ($extensions -notcontains [IO.Path]::GetExtension($found.Source).ToLowerInvariant()) { $found = $null }
}
if ($null -eq $found) {
  Write-Refusal "the command $Command is not a program or a script this shell can start"
  exit 2
}
$folder = Split-Path -Parent $reportPath
New-Item -ItemType Directory -Force -Path $folder | Out-Null
$stem = [IO.Path]::GetFileNameWithoutExtension($reportPath)
$csv = Join-Path $folder "$stem.power.csv"
$out = Join-Path $folder "$stem.power.json"

$code = 0
$sampler = $null
$failed = $null
try {
  $sampler = Start-BoardPowerSampler -Path $csv
  # A start that throws (a program the system will not run) is caught here, so no exception escapes
  # past the sampler's stop and the tool ends with its own code, not PowerShell's 1.
  try { & $found.Source @argv; $code = $LASTEXITCODE } catch { $failed = $_.Exception.Message }
} finally {
  Stop-BoardPowerSampler $sampler
}
if ($null -ne $failed) {
  Write-Refusal "the command $Command could not be started ($failed)"
  exit 2
}

# The windows: the report's own (a window's or a replay's frames), else its summary's (an offscreen
# flight's repeats).
$session = $null
if (Test-Path -LiteralPath $reportPath) {
  try { $session = Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json } catch { $session = $null }
}
$windows = @()
$source = 'none'
# A window list read as JSON: `[]` and `null` alike name none (`@($null)` is one element).
function Get-Windows($from) {
  if ($null -eq $from -or $from -is [string] -or -not $from.PSObject.Properties['measured']) { return @() }
  @($from.measured | Where-Object { $null -ne $_ })
}
if ($null -ne $session) {
  $windows = @(Get-Windows $session)
  if ($windows.Count -gt 0) { $source = 'report' }
  elseif ($session.PSObject.Properties['summary']) {
    $windows = @(Get-Windows $session.summary)
    if ($windows.Count -gt 0) { $source = 'summary' }
  }
}
$block = if ($null -ne $sampler -and $sampler.Absent) {
  Get-BoardPowerWindow -Samples @() -Absent $sampler.Absent
} elseif ($null -eq $session) {
  Get-BoardPowerWindow -Samples @() -Absent 'the session wrote no report'
} elseif ($windows.Count -eq 0) {
  Get-BoardPowerWindow -Samples @() -Absent 'the session''s report names no window of its frames (an engine-view before report version 5, or a run that drew none)'
} else {
  Get-BoardPower -Sampler $sampler -Summary ([pscustomobject]@{ measured = $windows })
}
$frames = if ($null -ne $session -and $session.PSObject.Properties['frames']) { $session.frames } else { $null }
$result = [ordered]@{
  format = 'engine.session.power'
  version = 1
  report = $reportPath
  exit_code = $code
  windows = [ordered]@{ source = $source; measured = $windows }
  frames = $frames
  board_power = $block
}
$result | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $out -Encoding utf8
Write-Output ("session-power: {0}; {1}" -f (Format-BoardPower $block), $out)
exit $code
