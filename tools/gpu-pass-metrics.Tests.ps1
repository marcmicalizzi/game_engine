#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/gpu-pass-metrics.ps1's reader (`read -JsonlOnly`) over small synthetic exports.
  Runs under CTest as `tools.gpu_pass_metrics`; no Nsight, no device.

.DESCRIPTION
  The exports are written in the row shape Nsight Systems 2026.6.1's jsonlines export has
  (one JSON object a line, its table in a "table" field; GPU_METRICS and TARGET_INFO_GPU_METRICS
  as read from a real metrics-only export on 2026-11-30; VULKAN_WORKLOAD's label rows as Nsight's
  own vulkan_gpu_marker_sum report reads them, a textId on a label and none on a workload):
  - two labels and twenty sampling instants give each pass exactly its own instants, a range is
    start-inclusive and end-exclusive, warps in flight is the three kinds summed, and an instant
    in no label is `(none)`;
  - a workload row with no textId (absent or null) is not a label;
  - the engine's gpu_ms is held against the labels named for its buckets, agreeing within a fifth
    and marked where it does not, and the flight's summary line is not read as a frame;
  - an export with no Vulkan trace lists the tables it holds and exits 3.

      pwsh tools/gpu-pass-metrics.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot 'gpu-pass-metrics.ps1'
$root = Join-Path ([System.IO.Path]::GetTempPath()) ('engine-gpu-pass-metrics-' + [guid]::NewGuid().ToString('N'))
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0

function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false }
  if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what) }
}

# The metric names a GB20x general set carries that the reader reads, under its own ids.
$metricNames = [ordered]@{ 7 = 'SMs Active [Throughput %]'; 8 = 'SM Issue [Throughput %]'
  10 = 'Vertex/Tess/Geometry Warps in Flight [Throughput %]'; 13 = 'Pixel Warps in Flight [Throughput %]'
  16 = 'Compute Warps in Flight [Throughput %]'; 19 = 'DRAM Read Bandwidth [Throughput %]'; 20 = 'DRAM Write Bandwidth [Throughput %]' }
$type = 281479271677952

function New-Export([string]$name, [switch]$NoVulkan, [string[]]$Frames) {
  $dir = Join-Path $root $name; New-Item -ItemType Directory -Force $dir | Out-Null
  $rows = [System.Collections.Generic.List[string]]::new()
  $rows.Add('{"id":0,"table":"StringIds","value":"GpuMetrics"}')
  foreach ($kv in $metricNames.GetEnumerator()) { $rows.Add(('{{"metricId":{0},"metricName":"{1}","sourceId":{2},"table":"TARGET_INFO_GPU_METRICS","typeId":{2},"typeName":""}}' -f $kv.Key, $kv.Value, $type)) }
  # Twenty instants 100 us apart from 1 ms: the first ten SM issue 10, the next ten 30; warps by
  # kind 5 + 10 + 20 = 35 everywhere; SMs active 90; DRAM 4 and 2.
  for ($i = 0; $i -lt 20; $i++) {
    $t = 1000000 + 100000 * $i
    $issue = if ($i -lt 10) { 10 } else { 30 }
    foreach ($kv in @(@(7, 90), @(8, $issue), @(10, 5), @(13, 10), @(16, 20), @(19, 4), @(20, 2))) {
      $rows.Add(('{{"metricId":{0},"rawTimestamp":{1},"table":"GPU_METRICS","timestamp":{1},"typeId":{2},"value":{3}.0}}' -f $kv[0], $t, $type, $kv[1]))
    }
  }
  if (-not $NoVulkan) {
    $rows.Add('{"id":501,"table":"StringIds","value":"resolve"}')
    $rows.Add('{"id":502,"table":"StringIds","value":"trace"}')
    # resolve [1, 2) ms: instants 0-9; trace [2, 2.8) ms: instants 10-17; 18 and 19 in none.
    $rows.Add('{"end":2000000,"globalPid":1,"start":1000000,"table":"VULKAN_WORKLOAD","textId":501}')
    $rows.Add('{"end":2800000,"globalPid":1,"start":2000000,"table":"VULKAN_WORKLOAD","textId":502}')
    # Workloads, not labels: one with a null textId over everything, one with none at all.
    $rows.Add('{"end":3000000,"globalPid":1,"start":900000,"table":"VULKAN_WORKLOAD","textId":null}')
    $rows.Add('{"end":3000000,"globalPid":1,"start":900000,"table":"VULKAN_WORKLOAD"}')
  }
  [System.IO.File]::WriteAllLines((Join-Path $dir 'profile.jsonl'), $rows)
  if ($Frames) { [System.IO.File]::WriteAllLines((Join-Path $dir 'frames.jsonl'), $Frames) }
  return $dir
}

function Invoke-Read([string]$dir) {
  $out = & pwsh -NoProfile -File $tool read -Out $dir -JsonlOnly 2>&1 | ForEach-Object { "$_" }
  return [pscustomobject]@{ code = $LASTEXITCODE; lines = $out; text = ($out -join "`n") }
}
function Get-Row($r, [string]$pass) { $r.lines | Where-Object { $_ -like "$pass | *" } | Select-Object -First 1 }

try {
  Write-Host 'gpu-pass-metrics reader tests'

  $frames = @(
    '{"frame":0,"gpu_ms":{"resolve":1.0,"trace":1.2,"total":3.0}}',
    '{"frame":1,"gpu_ms":{"resolve":1.0,"trace":1.2,"total":3.0}}',
    '{"format":"engine.flythrough.v1","gpu_ms":{"resolve":{"median":9.0}}}')
  $r = Invoke-Read (New-Export 'join' -Frames $frames)
  Test-That 'an export with metrics and labels is read (exit 0)' { $r.code -eq 0 }
  Test-That 'two labels, the workloads with no textId left out' { $r.text -match 'labels: 2 GPU ranges of 2 passes, 2 unlabelled workloads; 140 metric rows of 7 metrics' }
  $res = Get-Row $r 'resolve'; $tr = Get-Row $r 'trace'; $none = Get-Row $r '(none)'
  # pass | share | ms a frame | instances | samples | issue p50 / p90 | warps p50 / p90 (pixel / compute) | unal | active | dram
  Test-That 'resolve holds exactly its ten instants, SM issue 10' { $res -match '^resolve \| 55\.6% \| 1\.000 \| 1 \| 10 \| 10\.0 / 10\.0 \|' }
  Test-That 'trace holds its eight (the range ends before its end), SM issue 30' { $tr -match '^trace \| 44\.4% \| 0\.800 \| 1 \| 8 \| 30\.0 / 30\.0 \|' }
  Test-That 'the two instants after both ranges are (none)' { $none -match '^\(none\) \|  \|  \|  \| 2 \|' }
  Test-That 'warps in flight is the three kinds summed, pixel and compute beside' { $res -match '\| 35\.0 / 35\.0 \(10\.0 / 20\.0\) \|' }
  Test-That 'a metric the set lacks reads n/a; SMs active and DRAM are read' { $res -match '\| n/a \| 90\.0 \| 4\.0 / 2\.0$' }
  Test-That 'resolve agrees with the engine (1.0 against 1.0)' { ($r.lines | Where-Object { $_ -like 'resolve | 1.000 | 1.000 | resolve | agree' }).Count -eq 1 }
  Test-That 'trace is marked where the two differ by more than a fifth (0.8 against 1.2)' { ($r.lines | Where-Object { $_ -like 'trace | 1.200 | 0.800 | trace | DISAGREE*' }).Count -eq 1 }
  Test-That 'the summary line is not read as a frame (two records)' { $r.text -match "mean over the flight's 2 records" }

  $r = Invoke-Read (New-Export 'novulkan' -NoVulkan)
  Test-That 'an export with no Vulkan trace exits 3' { $r.code -eq 3 }
  Test-That 'and names what is missing' { $r.text -match 'Missing: the Vulkan trace \(no VULKAN_WORKLOAD table' }
  Test-That 'and lists the tables it holds with their rows and columns' { $r.text -match 'GPU_METRICS \(140\): metricId, rawTimestamp, table, timestamp, typeId, value' }
}
finally {
  if ($KeepTemp) { Write-Host "kept $root" } else { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
}

if ($failures.Count) {
  Write-Host "gpu-pass-metrics.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "gpu-pass-metrics.Tests: all $checks checks passed"
