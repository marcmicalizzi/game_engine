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
  - a Vulkan trace with no label, or an export with no metrics, lists what it holds and exits 3;
  - a metrics-only export (no VULKAN_WORKLOAD table) is read by warp kind: five 10 ms frames of
    pixel, both, compute and neither instants give each class its share and figures; the fold
    finds each frame's resolve as a run of pixel instants, holds its length and spacing against
    the records (read from `reconstructed` where present), bins the frame by milliseconds with the
    share that had nothing in flight; and dmon's watts are read inside the window and, apart,
    over the flight's other busy seconds.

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

function New-Export([string]$name, [switch]$NoVulkan, [switch]$NoLabels, [switch]$NoMetrics, [string[]]$Frames) {
  $dir = Join-Path $root $name; New-Item -ItemType Directory -Force $dir | Out-Null
  $rows = [System.Collections.Generic.List[string]]::new()
  $rows.Add('{"id":0,"table":"StringIds","value":"GpuMetrics"}')
  if (-not $NoMetrics) {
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
  }
  if (-not $NoVulkan) {
    $rows.Add('{"id":501,"table":"StringIds","value":"resolve"}')
    $rows.Add('{"id":502,"table":"StringIds","value":"trace"}')
    # resolve [1, 2) ms: instants 0-9; trace [2, 2.8) ms: instants 10-17; 18 and 19 in none.
    if (-not $NoLabels) {
      $rows.Add('{"end":2000000,"globalPid":1,"start":1000000,"table":"VULKAN_WORKLOAD","textId":501}')
      $rows.Add('{"end":2800000,"globalPid":1,"start":2000000,"table":"VULKAN_WORKLOAD","textId":502}')
    }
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

  $r = Invoke-Read (New-Export 'nolabels' -NoLabels)
  Test-That 'a Vulkan trace that holds no label exits 3' { $r.code -eq 3 }
  Test-That 'and names what is missing' { $r.text -match "Missing: the render graph's labels on the GPU" }
  Test-That 'and lists the tables it holds with their rows and columns' { $r.text -match 'GPU_METRICS \(140\): metricId, rawTimestamp, table, timestamp, typeId, value' }

  $r = Invoke-Read (New-Export 'nometrics' -NoMetrics -NoVulkan)
  Test-That 'an export with no metrics exits 3, naming them' { $r.code -eq 3 -and $r.text -match 'Missing: GPU metrics' }

  # The label-free read (record -MetricsOnly): five frames of 10 ms at 2 kHz, twenty instants a
  # frame: eight of pixel warps only (pixel 30, issue 20), one of both (pixel 10, compute 15,
  # issue 15), ten of compute only (compute 40, issue 10), one of neither (issue 1).
  $dir = Join-Path $root 'kinds'; New-Item -ItemType Directory -Force $dir | Out-Null
  $rows = [System.Collections.Generic.List[string]]::new()
  $rows.Add('{"localTime":"2026-11-30T14:40:00","systemClockNs":1,"table":"TARGET_INFO_SESSION_START_TIME","utcEpochNs":1,"utcTime":"2026-11-30T19:40:00"}')
  foreach ($kv in $metricNames.GetEnumerator()) { $rows.Add(('{{"metricId":{0},"metricName":"{1}","sourceId":{2},"table":"TARGET_INFO_GPU_METRICS","typeId":{2},"typeName":""}}' -f $kv.Key, $kv.Value, $type)) }
  for ($f = 0; $f -lt 5; $f++) {
    for ($k = 0; $k -lt 20; $k++) {
      $t = 1000000 + 10000000 * $f + 500000 * $k
      $v = if ($k -lt 8) { @(20, 30, 0) } elseif ($k -eq 8) { @(15, 10, 15) } elseif ($k -lt 19) { @(10, 0, 40) } else { @(1, 0, 0) }
      foreach ($m in @(@(7, 90), @(8, $v[0]), @(10, 0), @(13, $v[1]), @(16, $v[2]), @(19, 4), @(20, 2))) {
        $rows.Add(('{{"metricId":{0},"rawTimestamp":{1},"table":"GPU_METRICS","timestamp":{1},"typeId":{2},"value":{3}.0}}' -f $m[0], $t, $type, $m[1]))
      }
    }
  }
  [System.IO.File]::WriteAllLines((Join-Path $dir 'profile.jsonl'), $rows)
  [System.IO.File]::WriteAllLines((Join-Path $dir 'frames.jsonl'), @(
    '{"frame":0,"gpu_ms":{"resolve":9.0},"reconstructed":{"gpu_ms":{"resolve":4.0,"resolve_classify":0.5,"trace":3.0}},"gpu_frame":{"span_ms":9.5,"idle_ms":0.5}}',
    '{"frame":1,"gpu_ms":{"resolve":9.0},"reconstructed":{"gpu_ms":{"resolve":4.0,"resolve_classify":0.5,"trace":3.0}},"gpu_frame":{"span_ms":9.5,"idle_ms":0.5}}',
    '{"format":"engine.flythrough.v1","gpu_ms":{"resolve":{"median":9.0}}}'))
  [System.IO.File]::WriteAllLines((Join-Path $dir 'dmon.txt'), @(
    '#Date       Time        gpu    pwr  gtemp  mtemp     sm    mem   pclk',
    '#YYYYMMDD   HH:MM:SS    Idx      W      C      C      %      %    MHz',
    ' 20261130   14:39:58      0     80     40      -      5      1   2800',
    ' 20261130   14:40:00      0    400     60      -    100     10   2872',
    ' 20261130   14:40:02      0     90     40      -      5      1   2800',
    ' 20261130   14:40:10      0    350     60      -     99     20   2872'))
  $r = Invoke-Read $dir
  Test-That 'a metrics-only export is read without labels (exit 0)' { $r.code -eq 0 }
  Test-That 'it says it is metrics only, with its instants and their period' { $r.text -match 'metrics only \(no Vulkan trace, no labels\): 100 sampling instants over 0\.05 s, one every 500\.0 us' }
  # kind | instants | share | issue | warps | pixel | compute | vtg | active | dram read | dram write
  Test-That 'pixel only: 40 instants, issue 20, warps 30' { ($r.lines | Where-Object { $_ -like 'pixel | 40 | 40.0% | 20 (20–20) | 30 (30–30) | 30 (30–30) | 0 (0–0) | 0 | 90 (90–90) | 4 (4–4) | 2 (2–2)' }).Count -eq 1 }
  Test-That 'compute only: 50 instants, issue 10, warps 40' { ($r.lines | Where-Object { $_ -like 'compute | 50 | 50.0% | 10 (10–10) | 40 (40–40) | 0 (0–0) | 40 (40–40) |*' }).Count -eq 1 }
  Test-That 'both: 5 instants, warps the kinds summed (25)' { ($r.lines | Where-Object { $_ -like 'pixel+compute | 5 | 5.0% | 15 (15–15) | 25 (25–25) |*' }).Count -eq 1 }
  Test-That 'neither: 5 instants under the threshold' { ($r.lines | Where-Object { $_ -like 'neither | 5 | 5.0% | 1 (1–1) |*' }).Count -eq 1 }
  Test-That 'the fold finds five runs, each a frame''s resolve' { $r.text -match '5 runs of pixel-warp instants with no vtg warps, 5 of them at least 2 ms' }
  Test-That 'the run is 4.5 ms and the period 10 ms' { $r.text -match 'the run \(the resolve, by the signal\): 4\.50 ms at the median \(4\.50–4\.50\); from one run''s start to the next: 10\.00 ms' }
  Test-That 'the records are read from reconstructed, and the join checked against them' { $r.text -match 'the resolve''s buckets \(resolve \+ resolve_classify\) 4\.50 ms at the median; the frame on the card \(gpu_frame span \+ idle\) 10\.00 ms' -and $r.text -match 'run against the resolve''s buckets \+0\.00 ms' }
  Test-That 'the fold''s first millisecond is the resolve''s (issue 20, pixel 30)' { ($r.lines | Where-Object { $_ -like '0–1 | 10 | 20 (20–20) | 30 (30–30) | 30 | 0 |*' }).Count -eq 1 }
  Test-That 'the fold''s fifth millisecond holds the edge (both, then compute)' { ($r.lines | Where-Object { $_ -like '4–5 | 10 | 10 (10–15) |*' }).Count -eq 1 }
  Test-That 'the watts are the dmon seconds inside the captured window' { $r.text -match 'seconds of dmon\): power 400 \(400–400\) W, sm 100 \(100–100\) %' }
  Test-That 'and beside them the flight''s busy seconds outside it, idle seconds left out' { $r.text -match 'outside the window, 1 of them\): power 350 \(350–350\) W' }
  Test-That 'the fold says how much of each millisecond had nothing in flight' { ($r.lines | Where-Object { $_ -like '9–10 | 10 | *| 50%' }).Count -eq 1 }

  # Under --raster hw the visibility raster draws pixel warps beside its mesh shaders' vtg warps:
  # the same frames with five of each frame's compute instants (2.5 ms) made vtg+pixel instead.
  $hw = Join-Path $root 'kinds-hw'; New-Item -ItemType Directory -Force $hw | Out-Null
  $hwRows = foreach ($line in [System.IO.File]::ReadLines((Join-Path $dir 'profile.jsonl'))) {
    if ($line -match '"timestamp":(\d+)' -and (([long]$Matches[1] - 1000000) % 10000000) / 500000 -in 11..15) {
      $line -replace '("metricId":10,.*"value":)[0-9.]+', '${1}30.0' -replace '("metricId":13,.*"value":)[0-9.]+', '${1}30.0' -replace '("metricId":16,.*"value":)[0-9.]+', '${1}0.0'
    } else { $line }
  }
  [System.IO.File]::WriteAllLines((Join-Path $hw 'profile.jsonl'), [string[]]$hwRows)
  $r = Invoke-Read $hw
  Test-That 'under --raster hw the vtg+pixel instants are a class of their own' { ($r.lines | Where-Object { $_ -like 'vtg+pixel | 25 | 25.0% |*' }).Count -eq 1 }
  Test-That 'and never a frame''s resolve: still five runs, five anchors, 4.5 ms apart 10' { $r.text -match '5 runs of pixel-warp instants with no vtg warps, 5 of them at least 2 ms' -and $r.text -match 'signal\): 4\.50 ms at the median \(4\.50–4\.50\); from one run''s start to the next: 10\.00 ms' }
}
finally {
  if ($KeepTemp) { Write-Host "kept $root" } else { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
}

if ($failures.Count) {
  Write-Host "gpu-pass-metrics.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "gpu-pass-metrics.Tests: all $checks checks passed"
