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
  `--report <Report>`; with one, it must name `-Report`'s file. The tool ends with the command's
  exit code, or 2 when it refused to start it. The arguments are an array, so the tool is called
  with `&` from a script, never through `pwsh -File` (which reads `--report` as `-Report`):

      & tools/session-power.ps1 -Report <dir>/report.json -Command <engine-view> -ArgumentList @(<its arguments>)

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

$reportPath = [IO.Path]::GetFullPath($Report)
$argv = @($ArgumentList)
$named = [Array]::IndexOf([string[]]$argv, '--report')
if ($named -ge 0) {
  if ($named + 1 -ge $argv.Count -or [IO.Path]::GetFullPath($argv[$named + 1]) -ne $reportPath) {
    Write-Output "session-power: the command's --report is not -Report's file ($reportPath); refused"
    exit 2
  }
} else {
  $argv += @('--report', $reportPath)
}
$folder = Split-Path -Parent $reportPath
New-Item -ItemType Directory -Force -Path $folder | Out-Null
$stem = [IO.Path]::GetFileNameWithoutExtension($reportPath)
$csv = Join-Path $folder "$stem.power.csv"
$out = Join-Path $folder "$stem.power.json"

$code = 0
$sampler = $null
try {
  $sampler = Start-BoardPowerSampler -Path $csv
  & $Command @argv
  $code = $LASTEXITCODE
} finally {
  Stop-BoardPowerSampler $sampler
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
