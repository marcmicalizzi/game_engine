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
    over the flight's other busy seconds;
  - the read by starts (R285): three 10 ms frames of zones dealt their own instants at each
    -SampleAt (the default, start, included); the tie tied, shifted, refused past -MaxSkewMs, and
    "not checked" with its tables marked when nothing falls within reach (never "tied"); each
    label's instants by the zone they were dealt to; records with no zones named as recorded
    without renderer.frame.zones; and the names `record` scrubs from the capture's environment;
  - the three forms of the records' zones (R289): FrameGpu version 4's (name indices into the file's
    table, built from a record outside the window, and whole nanoseconds) and version 5's (each
    start the gap from the end of the zone before it, nested zones included) read zone for zone as
    version 3's; two files joined start a second table (segments); a file cut from its names refuses;
    and a line with its zones cut is, byte for byte, the line a flight without them writes.
  - what a read costs (T287): its last line and -ZonesJson's `reduction`, by phase, counted against
    the export; the export's C# reader over rows at each of its rules' edges, keeping only what the
    join reads whatever else the export holds; instants built by time, not file order; `nsys stats`
    only under -Stats; record's seconds after the flight kept in state.txt. New-Starts makes the
    fixture at any size (-FrameCount, -Filler, -Noise, -ExtraLabels), which is how bench.md's
    "What a read costs" was timed.

  -ReadTime runs none of the cases: it times the read of a ten-minute flight's records with the
  zones off and on and holds the difference to a tenth (R289; frame-waits-on-the-card.md §17). It is
  a measurement, a minute or more of one core, so CTest never runs it: a clock on a shared machine is
  no case. The file is 33,000 synthetic records of sixty zones, or those of -ReadFrom, a real
  flight's .jsonl with zones, repeated to that length; the off side is the same lines with
  `"zones_ns":null`. Two figures, each the median of -Rounds rounds taken in turns: the tool's own read
  of the records (Read-FrameRecords, the one judged, exit 1 over a tenth) and, for what any other
  reader pays, ConvertFrom-Json over the whole lines.

      pwsh tools/gpu-pass-metrics.Tests.ps1 [-KeepTemp]
      pwsh tools/gpu-pass-metrics.Tests.ps1 -ReadTime [-ReadFrom <frames.jsonl>] [-Rounds <n>]
#>
[CmdletBinding()]
param([switch]$KeepTemp, [switch]$ReadTime, [string]$ReadFrom = '', [ValidateRange(1, 99)][int]$Rounds = 5)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$tool = Join-Path $PSScriptRoot 'gpu-pass-metrics.ps1'
$root = Join-Path ([System.IO.Path]::GetTempPath()) ('engine-gpu-pass-metrics-' + [guid]::NewGuid().ToString('N'))
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0

# -Seen: what the check looked at, printed when it fails (docs/ci/tool-output.md: a failing check says
# what it met), so a failure in a gate's log can be read without running it again.
function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$Seen = $null) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false; Write-Host "       ($($_.Exception.Message))" }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    if ($Seen) { try { @(& $Seen) | ForEach-Object { Write-Host "       saw: $_" } } catch { Write-Host "       (what it saw does not print: $($_.Exception.Message))" } }
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

# The tool's own C# readers, taken from its text and compiled once in this process.
function Import-ToolReaders {
  $toolAst = [System.Management.Automation.Language.Parser]::ParseFile($tool, [ref]$null, [ref]$null)
  $text = $toolAst.FindAll({ param($a) $a -is [System.Management.Automation.Language.StringConstantExpressionAst] -and $a.Value -match 'namespace EngineNsys' }, $true) | Select-Object -First 1
  if (-not ('EngineNsys.ExportReader' -as [type])) { Add-Type -TypeDefinition $text.Value }
  return $toolAst
}

# -ReadTime (R289): what sixty zones a record cost the read of a ten-minute flight's file.
if ($ReadTime) {
  $toolAst = Import-ToolReaders
  $readFn = $toolAst.Find({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Read-FrameRecords' }, $true)
  . ([scriptblock]::Create($readFn.Extent.Text))
  $count = 33000   # ten minutes at 55 frames a second
  $over = $false
  New-Item -ItemType Directory -Force $root | Out-Null
  try {
    $source = [System.Collections.Generic.List[string]]::new()
    if ($ReadFrom) {
      foreach ($l in [System.IO.File]::ReadLines((Resolve-Path -LiteralPath $ReadFrom).Path)) { if ($l.StartsWith('{') -and $l.Contains('"gpu_frame"') -and $l.Contains('"zones_ns":{')) { $source.Add($l) } }
      if ($source.Count -eq 0) { Write-Host "no record of $ReadFrom carries zones_ns: fly it with renderer.frame.zones on"; exit 2 }
    } else {
      # Sixty zones end to end with a few microseconds between them, five of them nested in the
      # thirty-first, in a record whose other numbers are 120 doubles printed in full (some 3.6 KB, the
      # static world's record's size). The first record names the forty names, the rest name none.
      $gap = [System.Collections.Generic.List[long]]::new(); $len = [System.Collections.Generic.List[long]]::new(); $idx = [System.Collections.Generic.List[int]]::new()
      for ($z = 0; $z -lt 60; $z++) {
        $nested = $z -ge 31 -and $z -le 35
        $len.Add($(if ($z -eq 30) { 5000011 } elseif ($nested) { 900011 + 13 * $z } else { 20011 + 3001 * $z }))
        $gap.Add($(if ($z -eq 31) { -4998008 } elseif ($nested) { 1009 } else { 1009 + 331 * $z })); $idx.Add($z % 40)
      }
      $inv = [cultureinfo]::InvariantCulture
      $numbers = @(for ($n = 0; $n -lt 120; $n++) { '"bucket_{0}":{1}' -f $n, (0.0123456789012 * ($n + 1)).ToString('R', $inv) }) -join ','
      $table = @(for ($n = 0; $n -lt 40; $n++) { """zone $n""" }) -join ','
      for ($f = 0; $f -lt 1000; $f++) {
        $added = if ($f -eq 0) { $table } else { '' }
        $source.Add('{"repeat":0,"frame":' + $f + ',"gpu_ms":{' + $numbers + '},"gpu_frame":{"span_ms":17.25,"idle_ms":0.5,"first_ns":' + (5000000000000 + 18000000 * [long]$f) +
          ',"zones_ns":{"added":[' + $added + '],"name":[' + ($idx -join ',') + '],"gap_ns":[' + ($gap -join ',') + '],"ns":[' + ($len -join ',') + '],"dropped":0}}}')
      }
    }
    $onFile = Join-Path $root 'zones-on.jsonl'; $offFile = Join-Path $root 'zones-off.jsonl'
    $wOn = [System.IO.StreamWriter]::new($onFile); $wOff = [System.IO.StreamWriter]::new($offFile)
    try { for ($n = 0; $n -lt $count; $n++) { $l = $source[$n % $source.Count]; $wOn.WriteLine($l); $wOff.WriteLine([EngineNsys.FrameLine]::WithoutZones($l)) } }
    finally { $wOn.Dispose(); $wOff.Dispose() }
    # Wall seconds, and this process's processor seconds beside them: on a shared machine the wall holds
    # the waits for a core that the others' work costs, and the processor's time does not.
    $self = [Diagnostics.Process]::GetCurrentProcess()
    $timeOf = { param([scriptblock]$what)
      [GC]::Collect(); $self.Refresh(); $cpu = $self.TotalProcessorTime.TotalSeconds; $w = [Diagnostics.Stopwatch]::StartNew()
      $null = & $what
      $wall = $w.Elapsed.TotalSeconds; $self.Refresh(); [pscustomobject]@{ wall = $wall; cpu = $self.TotalProcessorTime.TotalSeconds - $cpu } }
    $whole = { param($path) foreach ($l in [System.IO.File]::ReadLines($path)) { $null = $l | ConvertFrom-Json -Depth 8 } }
    # The machine's state beside the figures: the processors' load over two seconds in which this
    # process sleeps, so what it reads is the others'.
    $machine = {
      if (-not $IsWindows) { return "load average $((Get-Content /proc/loadavg -ErrorAction SilentlyContinue) -split ' ' | Select-Object -First 1)" }
      $load = @((Get-Counter '\Processor(_Total)\% Processor Time' -SampleInterval 2 -MaxSamples 1).CounterSamples)[0].CookedValue
      '{0:F0} % of {1} logical processors busy, {2:F1} GB of memory free' -f $load, [Environment]::ProcessorCount, ((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB)
    }
    $before = "$((Get-Date).ToString('yyyy-MM-dd HH:mm')), $(& $machine)"
    $took = @{ toolOff = @(); toolOn = @(); wholeOff = @(); wholeOn = @() }
    $null = Read-FrameRecords $offFile; & $whole $offFile   # the first pass compiles what it runs: not timed
    for ($round = 0; $round -lt $Rounds; $round++) {
      $order = if ($round % 2) { @('On', 'Off') } else { @('Off', 'On') }
      foreach ($side in $order) {
        $path = if ($side -eq 'On') { $onFile } else { $offFile }
        $took["tool$side"] += & $timeOf { Read-FrameRecords $path }
        $took["whole$side"] += & $timeOf { & $whole $path }
      }
    }
    $mid = { param($of, $what) @($took[$of].$what | Sort-Object)[[int][math]::Floor($Rounds / 2)] }
    $a = & $mid 'toolOff' 'wall'; $b = & $mid 'toolOn' 'wall'; $c = & $mid 'wholeOff' 'wall'; $d = & $mid 'wholeOn' 'wall'
    Write-Host ('{0} records, {1:N1} MB with zones and {2:N1} MB without' -f $count, ((Get-Item $onFile).Length / 1e6), ((Get-Item $offFile).Length / 1e6))
    Write-Host ('the tool''s read of the records: {0:F2} s off, {1:F2} s on, {2:+0.0;-0.0} % (no more than 10)' -f $a, $b, (100 * ($b / $a - 1)))
    Write-Host ('ConvertFrom-Json of whole lines: {0:F2} s off, {1:F2} s on, {2:+0.0;-0.0} % (what a reader that does not cut the zones pays)' -f $c, $d, (100 * ($d / $c - 1)))
    Write-Host "the machine, this process idle: before, $before; after, $((Get-Date).ToString('HH:mm')), $(& $machine)"
    foreach ($kind in 'tool', 'whole') {
      $offCpu = & $mid "${kind}Off" 'cpu'; $onCpu = & $mid "${kind}On" 'cpu'
      Write-Host ('  {0}, processor seconds: {1:F2} off, {2:F2} on, {3:+0.0;-0.0} %' -f $kind, $offCpu, $onCpu, (100 * ($onCpu / $offCpu - 1)))
      foreach ($side in 'Off', 'On') { Write-Host ('  {0}{1}, wall (processor) by round: {2}' -f $kind, $side, (@($took["$kind$side"] | ForEach-Object { '{0:F2} ({1:F2})' -f $_.wall, $_.cpu }) -join ', ')) }
    }
    $over = $b -gt 1.1 * $a
  } finally { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
  if ($over) { Write-Host 'over the figure' -ForegroundColor Red; exit 1 }
  exit 0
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

function Invoke-Read([string]$dir, [string[]]$More = @()) {
  $r = Invoke-TestScript $tool read -Out $dir -JsonlOnly @More
  return [pscustomobject]@{ code = $r.Code; lines = $r.AllLines; text = ($r.AllLines -join "`n") }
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
  Test-That 'pixel only: 40 instants, issue 20, warps 30' { ($r.lines | Where-Object { $_ -like 'pixel | 40 | 40.0% | 20 (20-20) | 30 (30-30) | 30 (30-30) | 0 (0-0) | 0 | 90 (90-90) | 4 (4-4) | 2 (2-2)' }).Count -eq 1 }
  Test-That 'compute only: 50 instants, issue 10, warps 40' { ($r.lines | Where-Object { $_ -like 'compute | 50 | 50.0% | 10 (10-10) | 40 (40-40) | 0 (0-0) | 40 (40-40) |*' }).Count -eq 1 }
  Test-That 'both: 5 instants, warps the kinds summed (25)' { ($r.lines | Where-Object { $_ -like 'pixel+compute | 5 | 5.0% | 15 (15-15) | 25 (25-25) |*' }).Count -eq 1 }
  Test-That 'neither: 5 instants under the threshold' { ($r.lines | Where-Object { $_ -like 'neither | 5 | 5.0% | 1 (1-1) |*' }).Count -eq 1 }
  Test-That 'the fold finds five runs, each a frame''s resolve' { $r.text -match '5 runs of pixel-warp instants with no vtg warps, 5 of them at least 2 ms' }
  Test-That 'the run is 4.5 ms and the period 10 ms' { $r.text -match 'the run \(the resolve, by the signal\): 4\.50 ms at the median \(4\.50-4\.50\); from one run''s start to the next: 10\.00 ms' }
  Test-That 'the records are read from reconstructed, and the join checked against them' { $r.text -match 'the resolve''s buckets \(resolve \+ resolve_classify\) 4\.50 ms at the median; the frame on the card \(gpu_frame span \+ idle\) 10\.00 ms' -and $r.text -match 'run against the resolve''s buckets \+0\.00 ms' }
  Test-That 'the fold''s first millisecond is the resolve''s (issue 20, pixel 30)' { ($r.lines | Where-Object { $_ -like '0-1 | 10 | 20 (20-20) | 30 (30-30) | 30 | 0 |*' }).Count -eq 1 }
  Test-That 'the fold''s fifth millisecond holds the edge (both, then compute)' { ($r.lines | Where-Object { $_ -like '4-5 | 10 | 10 (10-15) |*' }).Count -eq 1 }
  Test-That 'the watts are the dmon seconds inside the captured window' { $r.text -match 'seconds of dmon\): power 400 \(400-400\) W, sm 100 \(100-100\) %' }
  Test-That 'and beside them the flight''s busy seconds outside it, idle seconds left out' { $r.text -match 'outside the window, 1 of them\): power 350 \(350-350\) W' }
  Test-That 'the fold says how much of each millisecond had nothing in flight' { ($r.lines | Where-Object { $_ -like '9-10 | 10 | *| 50%' }).Count -eq 1 }
  Test-That 'records with no zone starts say so and deal nothing by start' { $r.text -match 'carry no zone starts \(2 records with a GPU block and no zones: recorded without renderer\.frame\.zones, which `record` turns on, or before FrameGpu version 3\)' }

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
  Test-That 'and never a frame''s resolve: still five runs, five anchors, 4.5 ms apart 10' { $r.text -match '5 runs of pixel-warp instants with no vtg warps, 5 of them at least 2 ms' -and $r.text -match 'signal\): 4\.50 ms at the median \(4\.50-4\.50\); from one run''s start to the next: 10\.00 ms' }

  # The read by starts (R285): three frames of 10 ms from 1 ms into the session, each zone a class
  # of its own figures — cull [0, 1) ms, trace [1, 3), resolve [3, 8), accumulate [8, 9.5), and
  # 9.5 to 10 between zones — sampled every 500 us with timestamps 0.1 ms past the half
  # milliseconds, so each instant's middle falls inside one zone: 2, 4, 10 and 3 instants a frame,
  # 1 between zones, and one more instant after the last frame. The session starts at 5000 s on the
  # host's counter; the records' first marks are on it, or off it by -Skew ms, or zero.
  # -Top (T267): the same frames under the top-level set's names (gb20x-top, as its install's config
  # names them): no SMs active, compute warps in two queues (sync as the general set's compute, async 3
  # everywhere), DRAM as VRAM, and its memory columns, by zone: the L1's local-and-global stage 5, 7,
  # 40, 20 and 1 (cull, trace, resolve, accumulate, between), its tag hits twice that and misses 1, the
  # L2's hit rates 90 and 85, the RT core 60 in trace and 0 elsewhere, the pixel registers 50 in the
  # resolve and 0 elsewhere.
  # -Inst (T341, with -Top): the GCC's instruction columns as two forest captures of 2026-12-10
  # exported them: requests 20 % (cull, trace, between) and 40 % (resolve, accumulate), misses 2 and
  # 10 %, the GB/s forms 100 times the shares (so the miss share is 10 % and 25 %), constant hit 90.
  # The size (T287): -FrameCount frames of the same four zones (3 by default, the cases' fixture byte for
  # byte), -Filler more rates sampled at every instant (`Filler Rate <i>`, valued i: a real general set
  # samples 29 rates where the cases read 9), -Noise rows a instant of a table the reader does not read
  # (`VULKAN_API`, its columns a stand-in: the bulk of a real labelled export is neither metrics nor
  # labels), and -ExtraLabels labels a frame inside the cull zone (`extra.<i>`, the labelled capture's
  # other passes). The timings of bench.md's "What a read costs" are of these.
  function New-Starts([string]$name, [double]$Skew = 0, [switch]$Uncalibrated, [switch]$Labels, [switch]$Top, [switch]$Inst,
                      [int]$FrameCount = 3, [int]$Filler = 0, [int]$Noise = 0, [int]$ExtraLabels = 0, [switch]$Version4,
                      [switch]$Nested, [switch]$NestedGap, [switch]$NestedTie, [switch]$NestedVary) {
    $d = Join-Path $root $name; New-Item -ItemType Directory -Force $d | Out-Null
    $S = 5000000000000
    $last = 20 * $FrameCount
    $rows = [System.Collections.Generic.List[string]]::new()
    $rows.Add(('{{"localTime":"2026-11-30T14:40:00","systemClockNs":{0},"table":"TARGET_INFO_SESSION_START_TIME","utcEpochNs":1,"utcTime":"2026-11-30T19:40:00"}}' -f $S))
    $setNames = if ($Top) { [ordered]@{ 8 = 'SM Issue Stage Throughput [Throughput %]'; 10 = 'Vertex/Tess/Geometry Warps [Occupancy %]'; 13 = 'Pixel Warps [Occupancy %]'
        16 = 'Sync CS SM Warps [Occupancy %]'; 17 = 'Async CS SM Warps [Occupancy %]'; 19 = 'VRAM Read Bandwidth [Throughput %]'; 20 = 'VRAM Write Bandwidth [Throughput %]'
        30 = 'L1TEX Local+Global Data-Stage Throughput [Throughput %]'; 31 = 'L1TEX Tag-Stage Bandwidth (hit) [Throughput %]'; 32 = 'L1TEX Tag-Stage Bandwidth (miss) [Throughput %]'
        33 = 'VidL2 Sector Hit-Rate from L1TEX Reads [Ratio %]'; 34 = 'VidL2 Sector Hit-Rate [Ratio %]'; 35 = 'RTCORE Throughput [Throughput %]'; 36 = 'Pixel Register Allocation [Occupancy %]' } } else { $metricNames }
    # (Int keys of an ordered table index by position, so the copy is built with Add.)
    if ($Inst) { $copy = [ordered]@{}; foreach ($kv in $setNames.GetEnumerator()) { $copy.Add($kv.Key, $kv.Value) }; $setNames = $copy
      $setNames.Add(40, 'GCC Inst Bandwidth [Throughput %]'); $setNames.Add(41, 'GCC Inst Bandwidth [GB/s]'); $setNames.Add(42, 'GCC Inst Miss Bandwidth [Throughput %]')
      $setNames.Add(43, 'GCC Inst Miss Bandwidth [GB/s]'); $setNames.Add(44, 'GCC Constant Hit-Rate [Ratio %]') }
    foreach ($kv in $setNames.GetEnumerator()) { $rows.Add(('{{"metricId":{0},"metricName":"{1}","sourceId":{2},"table":"TARGET_INFO_GPU_METRICS","typeId":{2},"typeName":""}}' -f $kv.Key, $kv.Value, $type)) }
    $rows.Add('{"metricId":6,"metricName":"GR Active [Throughput %]","sourceId":281479271677952,"table":"TARGET_INFO_GPU_METRICS","typeId":281479271677952,"typeName":""}')
    for ($i = 0; $i -lt $Filler; $i++) { $rows.Add(('{{"metricId":{0},"metricName":"Filler Rate {1} [Throughput %]","sourceId":{2},"table":"TARGET_INFO_GPU_METRICS","typeId":{2},"typeName":""}}' -f (100 + $i), $i, $type)) }
    for ($k = 0; $k -le $last; $k++) {
      $t = 1100000 + 500000 * ($k + 1); $l = $k % 20
      # issue, pixel, compute, GR active, the L1's local-and-global stage by zone: cull, trace, resolve, accumulate, between.
      $v = if ($k -eq $last) { @(1, 0, 0, 5, 1) } elseif ($l -lt 2) { @(11, 0, 20, 81, 5) } elseif ($l -lt 6) { @(12, 0, 50, 82, 7) } elseif ($l -lt 16) { @(15, 20, 0, 83, 40) } elseif ($l -lt 19) { @(44, 0, 30, 84, 20) } else { @(1, 0, 0, 5, 1) }
      $values = @(@(6, $v[3]), @(7, 90), @(8, $v[0]), @(10, 0), @(13, $v[1]), @(16, $v[2]), @(19, 4), @(20, 2))
      if ($Top) {
        $values = @($values | Where-Object { $_[0] -ne 7 }) + @(@(17, 3), @(30, $v[4]), @(31, (2 * $v[4])), @(32, 1), @(33, 90), @(34, 85),
          @(35, $(if ($l -ge 2 -and $l -lt 6 -and $k -lt $last) { 60 } else { 0 })), @(36, $(if ($l -ge 6 -and $l -lt 16 -and $k -lt $last) { 50 } else { 0 })))
      }
      if ($Inst) {
        $big = $l -ge 6 -and $l -lt 19 -and $k -lt $last; $q = if ($big) { 40 } else { 20 }; $m = if ($big) { 10 } else { 2 }
        $values = @($values) + @(@(40, $q), @(41, (100 * $q)), @(42, $m), @(43, (100 * $m)), @(44, 90))
      }
      for ($i = 0; $i -lt $Filler; $i++) { $values += , @((100 + $i), $i) }
      foreach ($m in $values) {
        $rows.Add(('{{"metricId":{0},"rawTimestamp":{1},"table":"GPU_METRICS","timestamp":{1},"typeId":{2},"value":{3}.0}}' -f $m[0], $t, $type, $m[1]))
      }
      for ($i = 0; $i -lt $Noise; $i++) {
        $rows.Add(('{{"callchainId":null,"correlationId":{0},"end":{1},"eventClass":34,"globalTid":281479271677952,"nameId":{2},"returnValue":0,"start":{3},"table":"VULKAN_API"}}' -f ($k * 100 + $i), ($t + 2000), (900 + $i), $t))
      }
    }
    if ($Labels) {
      $rows.Add('{"id":501,"table":"StringIds","value":"resolve"}'); $rows.Add('{"id":502,"table":"StringIds","value":"trace"}')
      for ($i = 0; $i -lt $ExtraLabels; $i++) { $rows.Add(('{{"id":{0},"table":"StringIds","value":"extra.{1}"}}' -f (600 + $i), $i)) }
      for ($f = 0; $f -lt $FrameCount; $f++) {
        $b = 1000000 + 10000000 * $f
        $rows.Add(('{{"end":{0},"globalPid":1,"start":{1},"table":"VULKAN_WORKLOAD","textId":501}}' -f ($b + 8000000), ($b + 3000000)))
        $rows.Add(('{{"end":{0},"globalPid":1,"start":{1},"table":"VULKAN_WORKLOAD","textId":502}}' -f ($b + 3000000), ($b + 1000000)))
        for ($i = 0; $i -lt $ExtraLabels; $i++) {
          # (`$at`, not `$s`: PowerShell's names are case-blind, and `$S` is the session's clock.)
          $at = $b + [long](1000000 * $i / $ExtraLabels); $rows.Add(('{{"end":{0},"globalPid":1,"start":{1},"table":"VULKAN_WORKLOAD","textId":{2}}}' -f ($at + [long](1000000 / $ExtraLabels)), $at, (600 + $i)))
        }
      }
    }
    [System.IO.File]::WriteAllLines((Join-Path $d 'profile.jsonl'), $rows)
    $recs = for ($f = 0; $f -lt $FrameCount; $f++) {
      $first = if ($Uncalibrated) { 0 } else { $S + 1000000 + 10000000 * $f + [long]($Skew * 1e6) }
      if ($Version4) {
        # FrameGpu version 4 (R289): the same zones as name indices, starts and lengths in whole
        # nanoseconds (version 4 has no `zones`). The names joined the file's table in a
        # record before these (below), so these add none and the table is in another order.
        ('{{"frame":{0},"gpu_ms":{{"cull":1.0,"trace":2.0,"resolve":5.0,"total":9.5}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{1},"zones_ns":{{"added":[],"name":[3,1,0,2],"start_ns":[0,1000000,3000000,8000000],"ns":[1000000,2000000,5000000,1500000],"dropped":0}}}}}}' -f $f, $first)
      } elseif ($Nested) {
        # R406: two classes' draws inside the resolve's zone, sky [3, 5) and rigid [5, 8) ms, each
        # recorded after the zone round it, as the timer lists a nested zone.
        ('{{"frame":{0},"gpu_ms":{{"cull":1.0,"trace":2.0,"resolve":5.0,"total":9.5}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{1},"zones":[{{"name":"cull","start_ms":0.0,"ms":1.0}},{{"name":"trace","start_ms":1.0,"ms":2.0}},{{"name":"resolve","start_ms":3.0,"ms":5.0}},{{"name":"resolve sky","start_ms":3.0,"ms":2.0}},{{"name":"resolve rigid","start_ms":5.0,"ms":3.0}},{{"name":"accumulate","start_ms":8.0,"ms":1.5}}]}}}}' -f $f, $first)
      } elseif ($NestedGap) {
        # R408: the classes leave part of the resolve's zone, sky [3, 4) and rigid [5, 7) ms of its
        # [3, 8): the resolve's own two milliseconds are [4, 5) and [7, 8).
        ('{{"frame":{0},"gpu_ms":{{"cull":1.0,"trace":2.0,"resolve":5.0,"total":9.5}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{1},"zones":[{{"name":"cull","start_ms":0.0,"ms":1.0}},{{"name":"trace","start_ms":1.0,"ms":2.0}},{{"name":"resolve","start_ms":3.0,"ms":5.0}},{{"name":"resolve sky","start_ms":3.0,"ms":1.0}},{{"name":"resolve rigid","start_ms":5.0,"ms":2.0}},{{"name":"accumulate","start_ms":8.0,"ms":1.5}}]}}}}' -f $f, $first)
      } elseif ($NestedVary) {
        # R408: a class inside the resolve in every frame, the two varying by frame (frame modulo 3):
        # the resolve [3, 8), [3, 7), [3, 7); the sky [6, 8), [3, 7), [6, 7). The sky's median start
        # (6) plus its median length (2) ends at 8, past the resolve's median end (7); its median end
        # is 7.
        $rl = @(5.0, 4.0, 4.0)[$f % 3]; $ss = @(6.0, 3.0, 6.0)[$f % 3]; $sl = @(2.0, 4.0, 1.0)[$f % 3]
        ('{{"frame":{0},"gpu_ms":{{"cull":1.0,"trace":2.0,"resolve":{2},"total":9.5}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{1},"zones":[{{"name":"cull","start_ms":0.0,"ms":1.0}},{{"name":"trace","start_ms":1.0,"ms":2.0}},{{"name":"resolve","start_ms":3.0,"ms":{2}}},{{"name":"resolve sky","start_ms":{3},"ms":{4}}},{{"name":"accumulate","start_ms":8.0,"ms":1.5}}]}}}}' -f $f, $first, $rl, $ss, $sl)
      } elseif ($NestedTie) {
        # R408: one class drawn, its zone the resolve's own two stamps, listed after the resolve's.
        ('{{"frame":{0},"gpu_ms":{{"cull":1.0,"trace":2.0,"resolve":5.0,"total":9.5}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{1},"zones":[{{"name":"cull","start_ms":0.0,"ms":1.0}},{{"name":"trace","start_ms":1.0,"ms":2.0}},{{"name":"resolve","start_ms":3.0,"ms":5.0}},{{"name":"resolve sky","start_ms":3.0,"ms":5.0}},{{"name":"accumulate","start_ms":8.0,"ms":1.5}}]}}}}' -f $f, $first)
      } else {
        ('{{"frame":{0},"gpu_ms":{{"cull":1.0,"trace":2.0,"resolve":5.0,"total":9.5}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{1},"zones":[{{"name":"cull","start_ms":0.0,"ms":1.0}},{{"name":"trace","start_ms":1.0,"ms":2.0}},{{"name":"resolve","start_ms":3.0,"ms":5.0}},{{"name":"accumulate","start_ms":8.0,"ms":1.5}}]}}}}' -f $f, $first)
      }
    }
    if ($Version4) {
      # The file's first record, a second before the capture and so outside the read's window: its
      # names still join the table, and the three records the read takes name their zones by it.
      $early = if ($Uncalibrated) { 0 } else { $S - 1000000000 }
      $recs = @(('{{"frame":0,"repeat":0,"gpu_ms":{{"resolve":5.0,"total":5.0}},"gpu_frame":{{"span_ms":10.0,"idle_ms":0.0,"first_ns":{0},"zones_ns":{{"added":["resolve","trace","accumulate","cull"],"name":[0],"start_ns":[3000000],"ns":[5000000],"dropped":0}}}}}}' -f $early)) + @($recs)
    }
    [System.IO.File]::WriteAllLines((Join-Path $d 'frames.jsonl'), [string[]]$recs)
    return $d
  }
  # zone | ms a frame | share | instants | issue | warps | pixel | compute | vtg | active | dram r | dram w
  $r = Invoke-Read (New-Starts 'starts') @('-SampleAt', 'mid')
  Test-That 'by starts: the clocks tie by the session''s start on the host''s counter' { $r.code -eq 0 -and $r.text -match '3 frames of the records fall in the capture''s window \(3 carry zones\); the clocks tied' -and $r.text -match 'tied: the clocks agree within -TieToleranceMs 1 ms by the resolve''s runs of pixel warps' }
  Test-That 'the check by the signal reads the run''s start 0.35 ms after the zone''s (the sample''s phase)' { $r.text -match 'less the nearest resolve zone''s start, 0\.350 ms at the median' }
  Test-That 'the resolve holds its thirty instants, issue 15, pixel 20' { ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | 15 (15-15) | 20 (20-20) | 20 | 0 | 0 | 90 | 4 | 2' }).Count -eq 1 }
  Test-That 'trace, a compute zone, its twelve: issue 12, compute 50' { ($r.lines | Where-Object { $_ -like 'trace | 2.00 | 20.0% | 12 | 12 (12-12) | 50 (50-50) | 0 | 50 |*' }).Count -eq 1 }
  Test-That 'the zone after the resolve its nine, at issue 44' { ($r.lines | Where-Object { $_ -like 'accumulate | 1.50 | 15.0% | 9 | 44 (44-44) |*' }).Count -eq 1 }
  Test-That 'cull its six' { ($r.lines | Where-Object { $_ -like 'cull | 1.00 | 10.0% | 6 | 11 (11-11) |*' }).Count -eq 1 }
  Test-That 'what no zone names inside a frame, and after the last frame, apart' { ($r.lines | Where-Object { $_ -like '(between zones) |  | * | 3 | 1 (1-1) |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like '(between frames) |  | * | 1 | 1 (1-1) |*' }).Count -eq 1 }
  Test-That 'the other rates the set samples, by zone' { $r.text -match 'zone \| GR Active \[Throughput %\]' -and ($r.lines | Where-Object { $_ -like 'trace | 82' }).Count -eq 1 }

  # R406: a zone inside another (each class's draw inside the resolve's) takes the instants it holds,
  # the innermost first: the sky's four a frame and the rigid's six of the resolve's ten.
  $r = Invoke-Read (New-Starts 'starts-nested' -Nested) @('-SampleAt', 'mid')
  Test-That 'by starts: a zone inside the resolve''s holds its own instants, the innermost first' { $r.code -eq 0 -and ($r.lines | Where-Object { $_ -like 'resolve sky | 2.00 | 20.0% | 12 | 15 (15-15) |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'resolve rigid | 3.00 | 30.0% | 18 | 15 (15-15) |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'trace | 2.00 | 20.0% | 12 |*' }).Count -eq 1 }

  # R408: a row's milliseconds are its own instants' stretch. The resolve keeps the two milliseconds
  # no class holds, and the column of milliseconds sums to the frame's zones once (9.5 of its 10).
  $sumMs = { param($lines) $s = 0.0; foreach ($l in $lines) { if ($l -match '^.+? \| (\d+\.\d\d) \| \d+\.\d%') { $s += [double]$Matches[1] } }; $s }
  $r = Invoke-Read (New-Starts 'starts-nested-gap' -NestedGap) @('-SampleAt', 'mid')
  Test-That 'by starts: the resolve''s row is what no class holds, milliseconds and instants alike' { $r.code -eq 0 -and ($r.lines | Where-Object { $_ -like 'resolve | 2.00 | 20.0% | 12 | 15 (15-15) |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'resolve sky | 1.00 | 10.0% | 6 |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'resolve rigid | 2.00 | 20.0% | 12 |*' }).Count -eq 1 }
  Test-That 'by starts: the milliseconds a frame sum to the zones'' 9.5 once, nested or not' { [math]::Abs((& $sumMs $r.lines) - 9.5) -lt 1e-9 -and [math]::Abs((& $sumMs (Invoke-Read (New-Starts 'starts-flat') @('-SampleAt', 'mid')).lines) - 9.5) -lt 1e-9 }
  # A class zone with its resolve's own two stamps is inside it by the records' order: every instant
  # and every millisecond the class's, the resolve's none (it reads under the table's 0.05 ms floor).
  $r = Invoke-Read (New-Starts 'starts-nested-tie' -NestedTie) @('-SampleAt', 'mid')
  Test-That 'by starts: a class zone on its resolve''s own stamps is the inner one' { $r.code -eq 0 -and ($r.lines | Where-Object { $_ -like 'resolve sky | 5.00 | 50.0% | 30 | 15 (15-15) |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'resolve | *' }).Count -eq 0 -and [math]::Abs((& $sumMs $r.lines) - 9.5) -lt 1e-9 }

  # The same over eight frames, forty zones: past sixteen [Array]::Sort partitions, which does not
  # keep a tie in its order, so this is what holds the re-sort of a run of equal starts (R408, its
  # second reading: three frames are sorted by insertion, which keeps it anyway).
  $r = Invoke-Read (New-Starts 'starts-nested-tie-8' -NestedTie -FrameCount 8) @('-SampleAt', 'mid')
  Test-That 'by starts: over forty zones a class on its resolve''s stamps is still the inner one' { $r.code -eq 0 -and ($r.lines | Where-Object { $_ -like 'resolve sky | 5.00 | 50.0% |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'resolve | *' }).Count -eq 0 -and [math]::Abs((& $sumMs $r.lines) - 9.5) -lt 1e-9 }
  # With no clock tie one frame's layout is the zones' medians (R408, its second reading): a class
  # inside the resolve in every frame stays inside at the median start and the median end, where
  # the median start plus the median length ended a millisecond past the resolve's.
  $r = Invoke-Read (New-Starts 'starts-nested-vary' -NestedVary -Uncalibrated) @('-SampleAt', 'mid')
  Test-That 'with no clock tie a class inside the resolve in every frame stays inside the layout''s' { $r.code -eq 0 -and $r.text -match 'anchored on the resolve''s runs' -and ($r.lines | Where-Object { $_ -like 'resolve | 3.00 |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'resolve sky | 1.00 |*' }).Count -eq 1 }

  $r = Invoke-Read (New-Starts 'starts-skew' -Skew 3 -Labels) @('-SampleAt', 'mid')
  Test-That 'clocks 3 ms apart are found by the labels and the zones shifted by it' { $r.text -match 'the check, the labels: each resolve label''s start less the nearest resolve zone''s start, -3\.000 ms at the median' -and $r.text -match 'anchored: the clocks disagree by -3\.000 ms by the labels'' resolve ranges' }
  Test-That 'and once shifted every zone holds its own instants' { ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | 15 (15-15) |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'trace | 2.00 | 20.0% | 12 |*' }).Count -eq 1 }
  Test-That 'the two joins side by side, agreeing where the labels hold' { ($r.lines | Where-Object { $_ -like 'resolve | 5.000 / 5.000 | 30 / 30 | 15 / 15 | 20 / 20 | 0.0%' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'trace | 2.000 / 2.000 | 12 / 12 | 12 / 12 | 50 / 50 | 0.0%' }).Count -eq 1 }

  $r = Invoke-Read (New-Starts 'starts-uncal' -Uncalibrated) @('-SampleAt', 'mid')
  Test-That 'with no first mark one frame''s layout is placed at each run' { $r.text -match 'anchored on the resolve''s runs: no clock tie \(session clock 5000000000000, 3 of 3 records with no first mark\), so one frame''s layout \(4 zones, the median offsets from the resolve''s start over 3 frames\) is placed at each of 3 runs' }
  Test-That 'and the layout deals the resolve its thirty and trace its twelve' { ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 |*' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'trace | 2.00 | 20.0% | 12 |*' }).Count -eq 1 }

  # The default, -SampleAt start: every instant dealt a quarter millisecond after its timestamp, so
  # the resolve's run reads 0.85 ms after its zone's start, still inside the tolerance.
  $r = Invoke-Read (Join-Path $root 'starts')
  Test-That 'by default an instant is dealt at its period''s start, +0.25 ms' { $r.code -eq 0 -and $r.text -match 'an instant dealt at -SampleAt start, \+0\.250 ms from its timestamp' }
  Test-That 'and the check reads 0.85 ms, tied, with its share and spread' { $r.text -match 'less the nearest resolve zone''s start, 0\.850 ms at the median' -and $r.text -match 'tied: the clocks agree within -TieToleranceMs 1 ms by the resolve''s runs of pixel warps \(3 of 3 recorded frames matched, spread 0\.000 ms\)' }

  # -ToS: the read's window ends 12 ms after the first instant, so the records taken are the two
  # whose first mark falls in it, and the third frame's run is out of reach of them.
  $r = Invoke-Read (Join-Path $root 'starts') @('-SampleAt', 'mid', '-ToS', '0.012')
  Test-That 'a read window takes the records whose first mark falls in it' { $r.code -eq 0 -and $r.text -match '2 frames of the records fall in the capture''s window \(3 carry zones\)' -and $r.text -match 'tied: the clocks agree' }

  # M3 of the R285 review: records 60 ms off the capture's clock on 10 ms frames and no labels: no
  # run falls within reach of a recorded resolve, so nothing checked the tie, and it never reads
  # "tied"; every table says it rests on an unchecked tie. (Early, so the records stay inside the
  # window the reader takes them from; 60 ms late puts every first mark past the capture's end,
  # which is said in its own words.)
  $r = Invoke-Read (New-Starts 'starts-far' -Skew -60)
  Test-That 'no label and no run within reach: the tie is not checked, never "tied"' { $r.code -eq 0 -and $r.text -match 'the tie is not checked: 0 resolve labels or runs of pixel warps fell within 5\.00 ms of a recorded resolve, under the 2 \(half the 3 recorded frames\)' -and $r.text -notmatch 'tied: the clocks agree' }
  Test-That 'and the tables are marked as resting on it' { ($r.lines | Where-Object { $_ -like 'ON AN UNCHECKED TIE: By zone*' }).Count -eq 1 }

  $r = Invoke-Read (New-Starts 'starts-late' -Skew 60)
  Test-That 'every first mark past the capture''s window: not checked, nothing dealt, never "tied"' { $r.code -eq 0 -and $r.text -match 'the tie is not checked: none of the 3 records'' first marks falls in the capture''s window' -and $r.text -notmatch 'tied: the clocks agree' }

  # S5: a skew past -MaxSkewMs (4.5 ms against 4) is the premise failing, not a shift: exit 3.
  $r = Invoke-Read (New-Starts 'starts-refuse' -Skew 4.5 -Labels)
  Test-That 'a skew past -MaxSkewMs refuses (exit 3) and says why' { $r.code -eq 3 -and $r.text -match 'The read by starts refuses: the check finds the clocks -4\.500 ms apart by the labels'' resolve ranges' }

  # S4: where each label's instants went by starts, from the labelled capture shifted by 3 ms.
  $r = Invoke-Read (Join-Path $root 'starts-skew') @('-SampleAt', 'mid')
  Test-That 'each label''s instants by the zone they were dealt to' { ($r.lines | Where-Object { $_ -eq '  resolve: resolve 30' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -eq '  trace: trace 12' }).Count -eq 1 }

  # Version-3 records written with renderer.frame.zones off: a GPU block and no zones.
  $nz = Join-Path $root 'starts-nozones'; New-Item -ItemType Directory -Force $nz | Out-Null
  Copy-Item (Join-Path $root 'starts\profile.jsonl') $nz
  [System.IO.File]::WriteAllLines((Join-Path $nz 'frames.jsonl'), @('{"frame":0,"gpu_ms":{"resolve":5.0,"total":9.5},"gpu_frame":{"span_ms":10.0,"first_ns":5000001000000,"zones":[]}}'))
  $r = Invoke-Read $nz
  Test-That 'records without zones say they were recorded without renderer.frame.zones' { $r.code -eq 0 -and $r.text -match '1 records with a GPU block and no zones: recorded without renderer\.frame\.zones' }

  # R289, the two forms through one reader: the same capture beside FrameGpu version 4's records
  # (a name index into the file's table, whose names joined it in a record outside the window, and
  # whole nanoseconds) reads zone for zone as version 3's file does — the gate pairs a binary
  # against a kept one of the older version, so neither form may read differently.
  $zoneRows = { param($res) @($res.lines | Where-Object { $_ -match '^(cull|trace|resolve|accumulate|\(between (zones|frames)\)) \| ' }) }
  $r3 = Invoke-Read (Join-Path $root 'starts') @('-SampleAt', 'mid')
  $r4 = Invoke-Read (New-Starts 'starts-v4' -Version4) @('-SampleAt', 'mid')
  Test-That 'version 4 records: four carry zones, the three in the window read, the clocks tied' { $r4.code -eq 0 -and $r4.text -match '3 frames of the records fall in the capture''s window \(4 carry zones\); the clocks tied' } { $r4.lines | Select-Object -First 30 }
  Test-That 'version 4 records: every zone''s row as version 3''s file gives it' { $a = & $zoneRows $r3; $b = & $zoneRows $r4; $a.Count -ge 6 -and ($a -join "`n") -eq ($b -join "`n") } { & $zoneRows $r4 }
  # A version 4 file whose names never joined its table (a file cut after its first record): an
  # index no table names is a fault (the coordinator's decision on R289): the read refuses (exit 3),
  # says which index, and names no zone, neither with another zone's name nor with one it invents.
  $cut = Join-Path $root 'starts-v4-cut'; New-Item -ItemType Directory -Force $cut | Out-Null
  Copy-Item (Join-Path $root 'starts\profile.jsonl') $cut
  [System.IO.File]::WriteAllLines((Join-Path $cut 'frames.jsonl'), [string[]]@(Get-Content -LiteralPath (Join-Path $root 'starts-v4\frames.jsonl') | Select-Object -Skip 1))
  $cutJson = Join-Path $cut 'occupancy.json'
  $r = Invoke-Read $cut @('-SampleAt', 'mid', '-ZonesJson', $cutJson)
  $cutOcc = if (Test-Path $cutJson) { Get-Content -Raw $cutJson | ConvertFrom-Json } else { $null }
  Test-That 'version 4 records cut from their names: an index no table names refuses the read (exit 3), naming it' { $r.code -eq 3 -and $r.text -match 'The read by starts refuses: the record of frame 0 names zone index 3, which the file''s table does not hold \(it holds 0 names' -and $r.text -notmatch 'not in the file''s table\)' -and @(& $zoneRows $r).Count -eq 0 } { $r.lines | Select-Object -Last 12 }
  Test-That 'and -ZonesJson says refused, with the why and no zone' { $null -ne $cutOcc -and $cutOcc.state -eq 'refused' -and $cutOcc.why -match 'names zone index 3' -and @($cutOcc.zones).Count -eq 0 } { Get-Content -Raw $cutJson }
  # Two version 4 files joined into one: the first a single record (outside the window) naming the
  # zones in another order, then the whole of starts-v4's. The second file's first record adds names
  # the table holds, so it starts a new table: every zone reads as version 3's file gives it (by the
  # first table they would read cull as trace and trace as cull), and the read counts two tables.
  $joined = Join-Path $root 'starts-v4-joined'; New-Item -ItemType Directory -Force $joined | Out-Null
  Copy-Item (Join-Path $root 'starts\profile.jsonl') $joined
  $other = '{"frame":0,"repeat":0,"gpu_ms":{"resolve":5.0,"total":5.0},"gpu_frame":{"span_ms":10.0,"idle_ms":0.0,"first_ns":4998000000000,"zones_ns":{"added":["accumulate","cull","resolve","trace"],"name":[2],"start_ns":[3000000],"ns":[5000000],"dropped":0}}}'
  [System.IO.File]::WriteAllLines((Join-Path $joined 'frames.jsonl'), [string[]](@($other) + @(Get-Content -LiteralPath (Join-Path $root 'starts-v4\frames.jsonl'))))
  $joinedJson = Join-Path $joined 'occupancy.json'
  $r = Invoke-Read $joined @('-SampleAt', 'mid', '-ZonesJson', $joinedJson)
  $joinedOcc = if (Test-Path $joinedJson) { Get-Content -Raw $joinedJson | ConvertFrom-Json } else { $null }
  Test-That 'two version 4 files joined: a name added again starts a new table, and every zone reads as version 3''s' { $r.code -eq 0 -and (((& $zoneRows $r3) -join "`n") -eq ((& $zoneRows $r) -join "`n")) } { & $zoneRows $r }
  Test-That 'and the read counts the two tables (segments 2), in its text and in -ZonesJson' { $r.text -match 'name their zones in 2 tables' -and $null -ne $joinedOcc -and $joinedOcc.segments -eq 2 } { Get-Content -Raw $joinedJson }

  # FrameGpu version 5 (R289): each start the gap from the end of the zone before it. The version 4
  # file's records with their starts as gaps read zone for zone as version 3's file; so do the nested
  # classes of R408's gap fixture, the first of them a gap back over the resolve's five milliseconds.
  $toFive = { param([string]$name, [scriptblock]$edit)
    $d = Join-Path $root $name; New-Item -ItemType Directory -Force $d | Out-Null
    Copy-Item (Join-Path $root 'starts\profile.jsonl') $d
    [System.IO.File]::WriteAllLines((Join-Path $d 'frames.jsonl'), [string[]]@([System.IO.File]::ReadAllLines((Join-Path $root 'starts-v4\frames.jsonl')) | ForEach-Object { & $edit $_ }))
    $d }
  $flat = & $toFive 'starts-v5' { param($l) $l.Replace('"start_ns":[0,1000000,3000000,8000000]', '"gap_ns":[0,0,0,0]').Replace('"start_ns":[3000000]', '"gap_ns":[3000000]') }
  $r5 = Invoke-Read $flat @('-SampleAt', 'mid')
  Test-That 'version 5 records: no start left whole in the file, and every zone''s row as version 3''s and version 4''s files give it' {
    $text = [System.IO.File]::ReadAllText((Join-Path $flat 'frames.jsonl')); $a = & $zoneRows $r3; $b = & $zoneRows $r5
    -not $text.Contains('"start_ns"') -and $r5.code -eq 0 -and $r5.text -match '\(4 carry zones\); the clocks tied' -and $a.Count -ge 6 -and ($a -join "`n") -eq ($b -join "`n")
  } { $r5.lines | Select-Object -First 30 }
  $allRows = { param($res) @($res.lines | Where-Object { $_ -match '^(cull|trace|resolve( sky| rigid)?|accumulate|\(between (zones|frames)\)) \| ' }) }
  $nest = & $toFive 'starts-v5-nested' { param($l)
    $l.Replace('"cull"],"name":[0],"start_ns":[3000000]', '"cull","resolve sky","resolve rigid"],"name":[0],"gap_ns":[3000000]').Replace(
      '"name":[3,1,0,2],"start_ns":[0,1000000,3000000,8000000],"ns":[1000000,2000000,5000000,1500000]',
      '"name":[3,1,0,4,5,2],"gap_ns":[0,0,0,-5000000,1000000,1000000],"ns":[1000000,2000000,5000000,1000000,2000000,1500000]') }
  $r = Invoke-Read $nest @('-SampleAt', 'mid'); $rg = Invoke-Read (Join-Path $root 'starts-nested-gap') @('-SampleAt', 'mid')
  # (Sorted: three of the rows are 2 ms, and the table's order among equals is a hashtable's.)
  Test-That 'version 5 records: zones nested in the resolve''s read as version 3''s file gives them' { $a = @(& $allRows $rg | Sort-Object); $b = @(& $allRows $r | Sort-Object); $r.code -eq 0 -and $a.Count -ge 8 -and ($a -join "`n") -eq ($b -join "`n") } { & $allRows $r }
  # The line reader itself, the tool's own C#: the starts to the nanosecond in both packed forms, a
  # gap written wrapped (its start past what a signed 32-bit gap reaches) and an end past 2^32 with
  # it, the values flythrough_tests.cpp holds the writer to.
  $null = Import-ToolReaders
  $table = [System.Collections.Generic.List[string]]::new()
  $five = '{"frame":7,"gpu_frame":{"span_ms":1.0,"zones_ns":{"added":["a","b}\"{","c"],"name":[0,1,2,0,1],"gap_ns":[3,-1,-2000009,-303967306,94967294],"ns":[1000001,2000009,7999999,200000000,4294967295],"dropped":2},"first_ns":5},"cpu_ms":0.25}'
  $fresh = [EngineNsys.FrameLine]::AddNames($five, $table)
  $z5 = [EngineNsys.FrameLine]::Zones($five, $table)
  # By hand: 3; 1000004 - 1; 3000012 - 2000009; 9000002 - 303967306 + 2^32; 4199999992 + 94967294.
  $want = @(3, 1000003, 1000003, 3999999992, 4294967286)
  Test-That 'the line reader: every start of version 5''s gaps to the nanosecond, negative and wrapped ones, names with braces and quotes, and the dropped count' {
    $fresh -and $table.Count -eq 3 -and $table[1] -ceq 'b}"{' -and $z5.Unnamed -eq -1 -and $z5.Dropped -eq 2 -and
      (@($z5.Zones | ForEach-Object { $_.start_ms }) -join ',') -ceq (@($want | ForEach-Object { $_ / 1e6 }) -join ',') -and
      (@($z5.Zones | ForEach-Object { $_.ms }) -join ',') -ceq (@(1000001, 2000009, 7999999, 200000000, 4294967295 | ForEach-Object { $_ / 1e6 }) -join ',') -and
      (@($z5.Zones | ForEach-Object { $_.name }) -join ',') -ceq 'a,b}"{,c,a,b}"{'
  } { $z5.Zones | ConvertTo-Json -Compress; $want -join ',' }
  $four = $five.Replace('"gap_ns":[3,-1,-2000009,-303967306,94967294]', '"start_ns":[3,1000003,1000003,3999999992,4294967286]')
  $z4 = [EngineNsys.FrameLine]::Zones($four, $table)
  Test-That 'the line reader: version 4''s whole starts give the same zones' { ($z4.Zones | ConvertTo-Json -Compress) -ceq ($z5.Zones | ConvertTo-Json -Compress) } { $z4.Zones | ConvertTo-Json -Compress }
  Test-That 'the line reader: a line with its zones cut is the line a frame without them writes, and any other line is itself' {
    $off = '{"frame":7,"gpu_frame":{"span_ms":1.0,"zones_ns":null,"first_ns":5},"cpu_ms":0.25}'
    $three = '{"frame":7,"gpu_frame":{"zones":[{"name":"a","start_ms":0.0,"ms":1.0}]}}'; $short = $five.Substring(0, 90)
    [EngineNsys.FrameLine]::WithoutZones($five) -ceq $off -and [EngineNsys.FrameLine]::WithoutZones($four) -ceq $off -and
      @($off, $three, $short, '', '{"format":"engine.flythrough.v1"}' | Where-Object { [EngineNsys.FrameLine]::WithoutZones($_) -cne $_ }).Count -eq 0
  } { [EngineNsys.FrameLine]::WithoutZones($five) }
  Test-That 'the line reader: a block in neither form, in both, or with lists of different lengths is refused, never read' {
    $bad = @($five.Replace('"gap_ns"', '"begin_ns"'), $five.Replace('"dropped":2', '"start_ns":[0,0,0,0,0],"dropped":2'), $five.Replace('"gap_ns":[3,', '"gap_ns":['))
    $threw = 0; foreach ($l in $bad) { try { $null = [EngineNsys.FrameLine]::Zones($l, $table) } catch { $threw++ } }
    $threw -eq 3
  }
  # The same fault met by the whole read: a refusal like the unnamed index's, not an exception's exit.
  $odd = & $toFive 'starts-odd-form' { param($l) $l.Replace('"start_ns"', '"begin_ns"') }
  $oddJson = Join-Path $odd 'occupancy.json'
  $r = Invoke-Read $odd @('-SampleAt', 'mid', '-ZonesJson', $oddJson)
  $oddOcc = if (Test-Path $oddJson) { Get-Content -Raw $oddJson | ConvertFrom-Json } else { $null }
  Test-That 'records whose zones are in a form this reader does not know refuse the read (exit 3), naming the frame, in its text and in -ZonesJson' {
    $r.code -eq 3 -and $r.text -match 'The read by starts refuses the record of frame \d+.*: a frame record''s zones_ns is in neither form' -and @(& $zoneRows $r).Count -eq 0 -and
      $null -ne $oddOcc -and $oddOcc.state -eq 'refused' -and $oddOcc.why -match 'in neither form' -and @($oddOcc.zones).Count -eq 0
  } { $r.lines | Select-Object -Last 12 }
  # Every reader of a record's times cuts the zones first: no parse of a frame record's whole line is
  # left in the tool, so the read costs what it does with the zones off (R289; -ReadTime times it).
  Test-That 'the tool parses no frame record with its zones in it' {
    $src = Get-Content $tool -Raw
    ([regex]::Matches($src, [regex]::Escape('[EngineNsys.FrameLine]::WithoutZones($l) | ConvertFrom-Json'))).Count -eq 3 -and $src -notmatch '\$l \| ConvertFrom-Json'
  }

  # -ZonesJson (T260): the read by starts as data, the gate's recorded column. The tied capture's
  # zones, numbers as the table prints them; the records without zones and the refusal say why.
  $zj = Join-Path $root 'starts\occupancy.json'
  $r = Invoke-Read (Join-Path $root 'starts') @('-SampleAt', 'mid', '-ZonesJson', $zj)
  $o = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
  $res = @($o.zones | Where-Object { $_.zone -eq 'resolve' })[0]; $tr = @($o.zones | Where-Object { $_.zone -eq 'trace' })[0]
  Test-That '-ZonesJson: dealt, on a checked tie, three frames of 10 ms' { $r.code -eq 0 -and $o.state -eq 'dealt' -and $o.tie_checked -and $o.frames -eq 3 -and $o.frame_ms -eq 10 -and $o.tie -match '^tied:' }
  Test-That '-ZonesJson: the resolve 5 ms, 50 %, thirty instants, issue 15, warps 20, pixel 20' { $res.ms -eq 5 -and $res.share_pct -eq 50 -and $res.instants -eq 30 -and $res.issue.p50 -eq 15 -and $res.warps.p50 -eq 20 -and $res.pixel -eq 20 -and $res.dram_read -eq 4 -and $res.dram_write -eq 2 }
  Test-That '-ZonesJson: trace 2 ms, twelve instants, compute 50, and the two unnamed rows' { $tr.ms -eq 2 -and $tr.instants -eq 12 -and $tr.compute -eq 50 -and @($o.zones | Where-Object { $_.zone -like '(between*' }).Count -eq 2 }
  Test-That '-ZonesJson: the JSON is the invariant culture''s (a point, never a comma)' { (Get-Content -LiteralPath $zj -Raw) -match '"frame_ms": 10' -and (Get-Content -LiteralPath $zj -Raw) -notmatch '\d,\d' }
  $zj = Join-Path $nz 'occupancy.json'
  $r = Invoke-Read $nz @('-ZonesJson', $zj)
  $o = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
  Test-That '-ZonesJson of records with no zones: none, and why' { $o.state -eq 'none' -and $o.why -match 'renderer\.frame\.zones' -and @($o.zones).Count -eq 0 }
  $zj = Join-Path $root 'starts-refuse\occupancy.json'
  $r = Invoke-Read (Join-Path $root 'starts-refuse') @('-ZonesJson', $zj)
  $o = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
  Test-That '-ZonesJson of a refused tie: refused, exit 3, and why' { $r.code -eq 3 -and $o.state -eq 'refused' -and $o.why -match 'refuses' }

  # T267: either counter set's names from one table, the set named in the output and the table, and
  # the top-level set's memory columns by zone. The general set's fixture names its set.
  $r = Invoke-Read (Join-Path $root 'starts') @('-SampleAt', 'mid')
  Test-That 'the general set is named in the output (T267)' { $r.text -match 'metric set: gb20x \(GB20x''s general set\): 7 of the reader''s 8 columns' -and $r.text -notmatch 'Memory by zone' }
  $zj = Join-Path (Join-Path $root 'starts-top') 'occupancy.json'
  $r = Invoke-Read (New-Starts 'starts-top' -Top) @('-SampleAt', 'mid', '-ZonesJson', $zj)
  $o = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
  Test-That 'the top-level set is read by its own names and named, its memory columns found (T267)' { $r.code -eq 0 -and $r.text -match 'metric set: gb20x-top \(GB20x''s top-level overview\): 6 of the reader''s 8 columns, 7 of its 7 memory columns' -and $o.metric_set -eq 'gb20x-top' -and $o.state -eq 'dealt' }
  # zone | ms | share | instants | issue | warps | pixel | compute | vtg | SMs active | DRAM r | DRAM w
  Test-That 'top set: the resolve by its issue stage and pixel warps, compute the two queues summed, no SMs active (T267)' { ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | 15 (15-15) | 23 (23-23) | 20 | 3 | 0 | n/a | 4 | 2' }).Count -eq 1 }
  Test-That 'top set: trace''s compute warps are the sync and async queues summed (53) (T267)' { ($r.lines | Where-Object { $_ -like 'trace | 2.00 | 20.0% | 12 | 12 (12-12) | 53 (53-53) | 0 | 53 | 0 | n/a |*' }).Count -eq 1 }
  Test-That 'top set: the memory columns printed by zone (T267)' {
    $r.text -match 'zone \| L1 local\+global \| L1 tag hit \| L1 tag miss \| L2 hit from L1 reads \| L2 hit \| RT core \| pixel registers' -and
      ($r.lines | Where-Object { $_ -eq 'resolve | 40 | 80 | 1 | 90 | 85 | 0 | 50' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -eq 'trace | 7 | 14 | 1 | 90 | 85 | 60 | 0' }).Count -eq 1
  }
  Test-That 'top set: the memory columns in the table as data, and not again among the other rates (T267)' {
    $res = @($o.zones | Where-Object { $_.zone -eq 'resolve' })[0]
    $res.memory.'L1 local+global' -eq 40 -and $res.memory.'pixel registers' -eq 50 -and $res.warps.p50 -eq 23 -and $res.compute -eq 3 -and $null -eq $res.sms_active -and
      ($r.lines | Where-Object { $_ -eq 'zone | GR Active [Throughput %]' }).Count -eq 1
  }
  # T341: a top-level capture without the GCC's names reads as before it: the set line ends at the
  # memory columns, no instruction table, no `inst` in a zone; nor does the general set grow one.
  Test-That 'top set without the GCC''s names: no instruction columns, the set line and the zones as before (T341)' {
    $r.lines[0] -eq 'metric set: gb20x-top (GB20x''s top-level overview): 6 of the reader''s 8 columns, 7 of its 7 memory columns' -and $r.text -notmatch 'Instruction traffic' -and
      @($o.zones | Where-Object { $_.PSObject.Properties['inst'] }).Count -eq 0
  }
  $zj = Join-Path (Join-Path $root 'starts') 'occupancy-t341.json'
  $r = Invoke-Read (Join-Path $root 'starts') @('-SampleAt', 'mid', '-ZonesJson', $zj)
  Test-That 'the general set: no instruction columns either (T341)' {
    $r.lines[0] -eq 'metric set: gb20x (GB20x''s general set): 7 of the reader''s 8 columns' -and $r.text -notmatch 'Instruction traffic' -and
      @((Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json).zones | Where-Object { $_.PSObject.Properties['inst'] }).Count -eq 0
  }
  # T341: the GCC's instruction columns, under the names the export gives them, by zone; the miss
  # share misses over requests (25 % where requests are 4000 GB/s and misses 1000, 10 % elsewhere).
  $zj = Join-Path (Join-Path $root 'starts-inst') 'occupancy.json'
  $r = Invoke-Read (New-Starts 'starts-inst' -Top -Inst) @('-SampleAt', 'mid', '-ZonesJson', $zj)
  $o = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
  Test-That 'top set with the GCC''s names: the five found and named in the set line (T341)' {
    $r.code -eq 0 -and $r.lines[0] -eq 'metric set: gb20x-top (GB20x''s top-level overview): 6 of the reader''s 8 columns, 7 of its 7 memory columns, 5 of its 5 instruction columns (GCC Inst Bandwidth [Throughput %]; GCC Inst Miss Bandwidth [Throughput %]; GCC Inst Bandwidth [GB/s]; GCC Inst Miss Bandwidth [GB/s]; GCC Constant Hit-Rate [Ratio %])'
  } { $r.lines[0] }
  Test-That 'top set: the instruction columns by zone, the miss share beside them (T341)' {
    $r.text -match 'zone \| inst requests % \| inst misses % \| inst requests GB/s \| inst misses GB/s \| constant hit \| inst miss share' -and
      ($r.lines | Where-Object { $_ -eq 'resolve | 40 | 10 | 4000 | 1000 | 90 | 25.0' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -eq 'trace | 20 | 2 | 2000 | 200 | 90 | 10.0' }).Count -eq 1 -and
      ($r.lines | Where-Object { $_ -eq 'accumulate | 40 | 10 | 4000 | 1000 | 90 | 25.0' }).Count -eq 1
  } { $r.lines | Where-Object { $_ -like 'resolve | *' -or $_ -like 'trace | *' } }
  Test-That 'top set: the instruction figures a zone''s added `inst` in -ZonesJson, every other field where it was, and not among the other rates (T341)' {
    $res = @($o.zones | Where-Object { $_.zone -eq 'resolve' })[0]; $tr = @($o.zones | Where-Object { $_.zone -eq 'trace' })[0]
    $res.inst.'inst requests %' -eq 40 -and $res.inst.'inst misses GB/s' -eq 1000 -and $res.inst.'constant hit' -eq 90 -and $res.inst.'inst miss share' -eq 25 -and $tr.inst.'inst miss share' -eq 10 -and
      (@($res.PSObject.Properties.Name) -join ',') -eq 'zone,ms,share_pct,instants,issue,warps,pixel,compute,vtg,sms_active,dram_read,dram_write,memory,inst' -and
      $res.memory.'L1 local+global' -eq 40 -and $r.text -notmatch 'zone \| .*GCC Inst'
  } { (Get-Content -LiteralPath $zj -Raw) }
  # The label-free read under the top-level set's names: the kinds fixture renamed, its SMs active gone.
  $kt = Join-Path $root 'kinds-top'; New-Item -ItemType Directory -Force $kt | Out-Null
  $ren = @{ 'SMs Active [Throughput %]' = 'SM Throughput [Throughput %]'; 'SM Issue [Throughput %]' = 'SM Issue Stage Throughput [Throughput %]'
            'Vertex/Tess/Geometry Warps in Flight [Throughput %]' = 'Vertex/Tess/Geometry Warps [Occupancy %]'; 'Pixel Warps in Flight [Throughput %]' = 'Pixel Warps [Occupancy %]'
            'Compute Warps in Flight [Throughput %]' = 'Sync CS SM Warps [Occupancy %]'; 'DRAM Read Bandwidth [Throughput %]' = 'VRAM Read Bandwidth [Throughput %]'; 'DRAM Write Bandwidth [Throughput %]' = 'VRAM Write Bandwidth [Throughput %]' }
  # The set's second compute queue, async, 0 at every instant beside sync (a set's kinds are read only
  # when the export holds every one it names).
  $ktRows = foreach ($line in [System.IO.File]::ReadLines((Join-Path (Join-Path $root 'kinds') 'profile.jsonl'))) {
    foreach ($kv in $ren.GetEnumerator()) { $line = $line.Replace($kv.Key, $kv.Value) }; $line
    if ($line.Contains('"metricId":16,')) { ($line.Replace('"metricId":16,', '"metricId":17,').Replace('Sync CS SM Warps', 'Async CS SM Warps')) -replace '"value":[0-9.]+', '"value":0.0' }
  }
  [System.IO.File]::WriteAllLines((Join-Path $kt 'profile.jsonl'), [string[]]$ktRows)
  # A name the export spells otherwise reads n/a, never a zero (T267's reader): the general set with
  # its pixel warps renamed reads warps in flight n/a, not vtg and compute summed; an export of no set
  # the reader knows reads every column n/a, SMs active and DRAM included, as its first line says.
  foreach ($c in @(@{ n = 'starts-nopixel'; ren = @{ 'Pixel Warps in Flight [Throughput %]' = 'Pixel Warps Elsewhere [Throughput %]' } },
                   @{ n = 'starts-noset'; ren = @{ 'SM Issue [Throughput %]' = 'SM Issue Elsewhere [Throughput %]' } })) {
    $d = Join-Path $root $c.n; New-Item -ItemType Directory -Force $d | Out-Null
    Copy-Item -LiteralPath (Join-Path (Join-Path $root 'starts') 'frames.jsonl') -Destination $d
    $rows = foreach ($line in [System.IO.File]::ReadLines((Join-Path (Join-Path $root 'starts') 'profile.jsonl'))) { foreach ($kv in $c.ren.GetEnumerator()) { $line = $line.Replace($kv.Key, $kv.Value) }; $line }
    [System.IO.File]::WriteAllLines((Join-Path $d 'profile.jsonl'), [string[]]$rows)
  }
  $zj = Join-Path (Join-Path $root 'starts-nopixel') 'occupancy.json'
  $r = Invoke-Read (Join-Path $root 'starts-nopixel') @('-SampleAt', 'mid', '-ZonesJson', $zj)
  $res = @((Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json).zones | Where-Object { $_.zone -eq 'resolve' })[0]
  Test-That 'a warp kind the export lacks: warps in flight n/a, never the other kinds summed (T267''s reader)' {
    $r.text -match 'metric set: gb20x \(GB20x''s general set\): 6 of the reader''s 8 columns' -and ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | 15 (15-15) | n/a | n/a | 0 | 0 | 90 | 4 | 2' }).Count -eq 1 -and
      $null -eq $res.warps.p50 -and $res.issue.p50 -eq 15
  }
  $zj = Join-Path (Join-Path $root 'starts-noset') 'occupancy.json'
  $r = Invoke-Read (Join-Path $root 'starts-noset') @('-SampleAt', 'mid', '-ZonesJson', $zj)
  $res = @((Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json).zones | Where-Object { $_.zone -eq 'resolve' })[0]
  Test-That 'no set the reader knows: every column n/a, as the first line says, and none in the table as data (T267''s reader)' {
    $r.lines[0] -match '^metric set: none the reader knows' -and ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | n/a | n/a | n/a | n/a | n/a | n/a | n/a | n/a' }).Count -eq 1 -and
      $null -eq $res.warps.p50 -and $null -eq $res.issue.p50 -and $null -eq $res.sms_active -and $null -eq $res.dram_read
  }
  $r = Invoke-Read $kt
  Test-That 'the label-free read takes the top-level set''s names, SMs active n/a (T267)' { $r.code -eq 0 -and $r.text -match 'metric set: gb20x-top' -and ($r.lines | Where-Object { $_ -like 'pixel | 40 | 40.0% | 20 (20-20) | 30 (30-30) | 30 (30-30) | 0 (0-0) | 0 | n/a | 4 (4-4) | 2 (2-2)' }).Count -eq 1 -and ($r.lines | Where-Object { $_ -like 'compute | 50 | 50.0% | 10 (10-10) | 40 (40-40) | 0 (0-0) | 40 (40-40) |*' }).Count -eq 1 }

  # -DropRaw (T260): the raw files (report, export, database) gone once read, on a refusal too; the
  # frame records and the reduced table kept.
  foreach ($c in @(@{ n = 'starts'; code = 0 }, @{ n = 'starts-refuse'; code = 3 })) {
    $d = Join-Path $root "drop-$($c.n)"; New-Item -ItemType Directory -Force $d | Out-Null
    Copy-Item (Join-Path $root "$($c.n)\profile.jsonl"), (Join-Path $root "$($c.n)\frames.jsonl") $d
    Set-Content (Join-Path $d 'profile.nsys-rep') 'raw' -NoNewline; Set-Content (Join-Path $d 'profile.sqlite') 'raw' -NoNewline
    $r = Invoke-Read $d @('-DropRaw', '-ZonesJson', (Join-Path $d 'occupancy.json'))
    Test-That "-DropRaw on $($c.n): exit $($c.code), the report, export and database gone and named, the records and the table kept" {
      $r.code -eq $c.code -and -not (Test-Path (Join-Path $d 'profile.jsonl')) -and -not (Test-Path (Join-Path $d 'profile.nsys-rep')) -and -not (Test-Path (Join-Path $d 'profile.sqlite')) -and
        (Test-Path (Join-Path $d 'frames.jsonl')) -and (Test-Path (Join-Path $d 'occupancy.json')) -and $r.text -match 'raw files deleted: .*profile\.nsys-rep \(3 bytes\)'
    }
  }

  # T287: what a read costs, said as its last line and kept in -ZonesJson as `reduction`, counted
  # against the export itself; on a refusal and on the labelled join's way out too.
  $sp = Join-Path $root 'starts\profile.jsonl'; $sl = [System.IO.File]::ReadAllLines($sp)
  $zj = Join-Path $root 'starts\occupancy-t287.json'
  $r = Invoke-Read (Join-Path $root 'starts') @('-SampleAt', 'mid', '-ZonesJson', $zj)
  $red = (Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json).reduction
  Test-That 'the read says what it cost as its last line, and -ZonesJson keeps it by phase, counted against the export (T287)' {
    $r.code -eq 0 -and $r.lines[-1] -like 'read: the reduction took * s (export *, stats *, parse *, instants *, records *, deal *, zone tables *, label-free *); * bytes of export, * lines, * metric rows, 61 instants' -and
      $red.seconds -gt 0 -and $red.export_bytes -eq (Get-Item -LiteralPath $sp).Length -and $red.lines -eq $sl.Count -and
      $red.metric_rows -eq @($sl | Where-Object { $_.Contains('"table":"GPU_METRICS"') }).Count -and $red.instants -eq 61 -and
      (@($red.phases.PSObject.Properties.Name) -join ',') -eq 'export,stats,parse,instants,records,deal,zone tables,label-free'
  } { $r.lines[-1]; $red | ConvertTo-Json -Depth 3 -Compress }
  $zj = Join-Path $root 'starts-refuse\occupancy-t287.json'
  $r = Invoke-Read (Join-Path $root 'starts-refuse') @('-ZonesJson', $zj)
  $o = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
  Test-That 'a refused read keeps its cost too, its phases to where it stopped (T287)' {
    $r.code -eq 3 -and $o.state -eq 'refused' -and $o.reduction.seconds -gt 0 -and $r.lines[-1] -like 'read: the reduction took*' -and
      (@($o.reduction.phases.PSObject.Properties.Name) -join ',') -eq 'export,stats,parse,instants,records,tie'
  } { $r.lines[-1] }
  $r = Invoke-Read (Join-Path $root 'join')
  Test-That 'the labelled join says what it cost as its last line (T287)' { $r.code -eq 0 -and $r.lines[-1] -like 'read: the reduction took * s (export *, stats *, parse *, instants *, records *, labels *); *, 140 metric rows, 20 instants' } { $r.lines[-1] }

  # T287: the export's reader, the tool's own C# taken from its text, over rows at each of the loop's
  # edges: a second session start (counted, not kept), the first metric row parsed whole (an exponent
  # value), one earlier in time later in the file, one with no typeId (its own metric), one with a null
  # value (counted, not kept), a label, a workload with a null textId and one with none, a row with no
  # table, an empty line, and rows of a table nobody reads (counted, columns listed, not kept).
  $tast = Import-ToolReaders
  $edge = Join-Path $root 'reader-edges.jsonl'
  [System.IO.File]::WriteAllLines($edge, [string[]]@(
    '{"localTime":"2026-11-30T14:40:00","systemClockNs":7,"table":"TARGET_INFO_SESSION_START_TIME"}',
    '{"localTime":"2026-11-30T14:40:01","systemClockNs":8,"table":"TARGET_INFO_SESSION_START_TIME"}',
    '{"metricId":8,"metricName":"SM Issue [Throughput %]","table":"TARGET_INFO_GPU_METRICS","typeId":5}',
    '{"metricId":8,"table":"GPU_METRICS","timestamp":200,"typeId":5,"value":1.5e1}',
    '{"metricId":8,"table":"GPU_METRICS","timestamp":100,"typeId":5,"value":-2}',
    '{"metricId":9,"table":"GPU_METRICS","timestamp":100,"value":3.0}',
    '{"metricId":8,"table":"GPU_METRICS","timestamp":300,"typeId":5,"value":null}',
    '{"id":501,"table":"StringIds","value":"resolve"}',
    '{"end":20,"start":10,"table":"VULKAN_WORKLOAD","textId":501}',
    '{"end":20,"start":10,"table":"VULKAN_WORKLOAD","textId":null}',
    '{"end":20,"start":10,"table":"VULKAN_WORKLOAD"}',
    '{"x":1}', '',
    '{"callchainId":null,"start":1,"table":"VULKAN_API"}', '{"callchainId":null,"start":2,"table":"VULKAN_API"}'))
  $x = [EngineNsys.ExportReader]::Read($edge)
  $tb = @{}; foreach ($t in $x.Tables) { $tb[$t.Name] = $t }
  Test-That 'the reader: every line counted, every table counted in order with its first row''s columns (T287)' {
    $x.Lines -eq 15 -and (@($x.Tables | ForEach-Object Name) -join ',') -eq 'TARGET_INFO_SESSION_START_TIME,TARGET_INFO_GPU_METRICS,GPU_METRICS,StringIds,VULKAN_WORKLOAD,(untagged),VULKAN_API' -and
      $tb['TARGET_INFO_SESSION_START_TIME'].Count -eq 2 -and $tb['VULKAN_WORKLOAD'].Count -eq 3 -and $tb['VULKAN_API'].Count -eq 2 -and
      (@($tb['(untagged)'].Columns) -join ',') -eq 'x' -and (@($tb['VULKAN_API'].Columns) -join ',') -eq 'callchainId,start,table'
  } { $x | ConvertTo-Json -Depth 3 -Compress }
  Test-That 'the reader: metric rows counted, kept with a timestamp, an id and a value, in file order, keyed by type and id (T287)' {
    $x.MetricRows -eq 4 -and (@($x.Ts) -join ',') -eq '200,100,100' -and (@($x.Vs) -join ',') -eq '15,-2,3' -and (@($x.Ms) -join ',') -eq '0,0,1' -and
      (@($x.MetricKeys) -join ',') -eq '5/8,/9'
  } { $x | ConvertTo-Json -Depth 3 -Compress }
  Test-That 'the reader: a label where the textId is there and not null, the rest workloads; only the names, strings and first session start kept (T287)' {
    $x.LabelStart.Count -eq 1 -and $x.LabelStart[0] -eq 10 -and $x.LabelEnd[0] -eq 20 -and $x.LabelText[0] -eq '501' -and $x.Workloads -eq 2 -and
      $x.Kept.Count -eq 3 -and $x.Kept[0] -match 'systemClockNs":7' -and $x.Kept[1] -match 'TARGET_INFO_GPU_METRICS' -and $x.Kept[2] -match 'StringIds'
  } { $x.Kept }
  # What the reader keeps does not grow with the rows it does not read: the labelled fixture with five
  # rows of another table an instant (305) keeps what the plain one keeps, and reads the same zones.
  $nd = New-Starts 'starts-noise' -Labels -Noise 5
  $xn = [EngineNsys.ExportReader]::Read((Join-Path $nd 'profile.jsonl'))
  $r = Invoke-Read $nd @('-SampleAt', 'mid')
  Test-That 'rows the reader does not read are counted and not kept, and change no figure (T287)' {
    $xn.Kept.Count -eq 1 + 8 + 2 -and @($xn.Tables | Where-Object Name -eq 'VULKAN_API')[0].Count -eq 305 -and $xn.Ts.Count -eq 61 * 8 -and
      ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | 15 (15-15) | 20 (20-20) | 20 | 0 | 0 | 90 | 4 | 2' }).Count -eq 1 -and
      ($r.lines | Where-Object { $_ -like 'trace | 2.00 | 20.0% | 12 | 12 (12-12) | 50 (50-50) | 0 | 50 |*' }).Count -eq 1
  } { $r.lines | Where-Object { $_ -like 'resolve | *' -or $_ -like 'trace | *' } }
  # The instants are built by time, not by file order: the plain fixture's metric rows in reverse.
  $rv = Join-Path $root 'starts-reversed'; New-Item -ItemType Directory -Force $rv | Out-Null
  Copy-Item -LiteralPath (Join-Path $root 'starts\frames.jsonl') -Destination $rv
  $metricLines = @($sl | Where-Object { $_.Contains('"table":"GPU_METRICS"') }); [array]::Reverse($metricLines)
  [System.IO.File]::WriteAllLines((Join-Path $rv 'profile.jsonl'), [string[]](@($sl | Where-Object { -not $_.Contains('"table":"GPU_METRICS"') }) + $metricLines))
  $r = Invoke-Read $rv @('-SampleAt', 'mid')
  Test-That 'metric rows in reverse order read the same zones (T287)' {
    ($r.lines | Where-Object { $_ -like 'resolve | 5.00 | 50.0% | 30 | 15 (15-15) | 20 (20-20) | 20 | 0 | 0 | 90 | 4 | 2' }).Count -eq 1 -and
      ($r.lines | Where-Object { $_ -like 'accumulate | 1.50 | 15.0% | 9 | 44 (44-44) |*' }).Count -eq 1
  } { $r.lines | Where-Object { $_ -like '* | *' } | Select-Object -First 8 }

  # T287: `nsys stats` (a second export, to SQLite, that nothing reads) only under -Stats. A stand-in
  # nsys (ENGINE_NSYS) that logs its calls; the export is already there, so only stats could be asked.
  $sd = Join-Path $root 'stats-optin'; New-Item -ItemType Directory -Force $sd | Out-Null
  Copy-Item -LiteralPath $sp, (Join-Path $root 'starts\frames.jsonl') -Destination $sd
  Set-Content -LiteralPath (Join-Path $sd 'profile.nsys-rep') 'raw' -NoNewline
  $standin = Join-Path $root 'nsys-standin.ps1'
  Set-Content -LiteralPath $standin -Value 'Add-Content -LiteralPath (Join-Path $env:ENGINE_T287_CALLS ''calls.txt'') -Value (''nsys '' + $args[0]); exit 0'
  $savedNsys = $env:ENGINE_NSYS
  try {
    $env:ENGINE_NSYS = $standin; $env:ENGINE_T287_CALLS = $sd
    $null = Invoke-TestScript $tool read -Out $sd; $c1 = $LASTEXITCODE
    $calls1 = @(Get-Content -LiteralPath (Join-Path $sd 'calls.txt') -ErrorAction SilentlyContinue)
    $null = Invoke-TestScript $tool read -Out $sd -Stats; $c2 = $LASTEXITCODE
    $calls2 = @(Get-Content -LiteralPath (Join-Path $sd 'calls.txt') -ErrorAction SilentlyContinue)
  } finally { $env:ENGINE_NSYS = $savedNsys; Remove-Item Env:ENGINE_T287_CALLS -ErrorAction SilentlyContinue }
  Test-That 'a read runs no nsys stats unless -Stats asks for it (T287)' { $c1 -eq 0 -and $calls1.Count -eq 0 -and $c2 -eq 0 -and ($calls2 -join ',') -eq 'nsys stats' } { "exit $c1, $c2; calls: $($calls2 -join ', ')" }

  # The capture's environment: the names `record` removes before nsys starts (names only; no test
  # reads or prints a value). The function is the tool's own, taken from its text.
  $ast = [System.Management.Automation.Language.Parser]::ParseFile($tool, [ref]$null, [ref]$null)
  $fn = $ast.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Select-ScrubbedNames' }, $true) | Select-Object -First 1
  Invoke-Expression $fn.Extent.Text
  $names = @('PATH', 'OPENAI_API_KEY', 'gh_token', 'My_Secret', 'DB_PASSWORD', 'PASSWD', 'AWS_CREDENTIALS', 'HTTP_AUTH', 'COOKIE_JAR', 'HOME', 'TEMP', 'ENGINE_GPU_LOCK_OWNER', 'NUMBER_OF_PROCESSORS')
  $gone = @(Select-ScrubbedNames $names)
  Test-That 'the scrub removes every name that reads as a secret, any case' { ($gone -join ',') -eq 'OPENAI_API_KEY,gh_token,My_Secret,DB_PASSWORD,PASSWD,AWS_CREDENTIALS,HTTP_AUTH,COOKIE_JAR' }
  Test-That 'and keeps the rest' { @($names | Where-Object { $_ -notin $gone }) -join ',' -eq 'PATH,HOME,TEMP,ENGINE_GPU_LOCK_OWNER,NUMBER_OF_PROCESSORS' }
  Test-That 'the wrapper record writes runs it before nsys starts' { $src = Get-Content $tool -Raw; $src.IndexOf('foreach ($n in $scrubbed) { Remove-Item -LiteralPath "Env:$n" }') -gt 0 -and $src.IndexOf('foreach ($n in $scrubbed)') -lt $src.IndexOf('''& $nsys @argv') }

  # T267: the flight's summary, the records' last line, read from the file's end in bounded time. The
  # function is the tool's own, taken from its text; a record of 400 lines of 24 KB (9.6 MB) before it.
  $fn = $ast.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Read-LastLine' }, $true) | Select-Object -First 1
  Invoke-Expression $fn.Extent.Text
  $ll = Join-Path $root 'last-line'; New-Item -ItemType Directory -Force $ll | Out-Null
  $long = '{"frame":0,"pad":"' + ('x' * 24000) + '"}'
  $summary = '{"format":"engine.flythrough.v1","measured":[{"from":1,"to":2}],"note":"é"}'
  $f1 = Join-Path $ll 'frames.jsonl'
  $w = [System.IO.StreamWriter]::new($f1, $false, [System.Text.UTF8Encoding]::new($false)); for ($i = 0; $i -lt 400; $i++) { $w.Write($long + "`n") }; $w.Write($summary + "`n"); $w.Close()
  $got = Read-LastLine -Path $f1
  Test-That 'the last line of 9.6 MB of long lines, reading one block (64 KB) and no more (T267)' { $got.Line -eq $summary -and $got.BytesRead -le 65536 -and (Get-Item $f1).Length -gt 9000000 }
  # A last line longer than a block is read whole, and only it and one block; CRLF and no final break.
  $big = '{"format":"engine.flythrough.v1","pad":"' + ('y' * 200000) + '"}'
  $f2 = Join-Path $ll 'big.jsonl'; [System.IO.File]::WriteAllText($f2, ($long + "`r`n") * 50 + $big)
  $got = Read-LastLine -Path $f2
  Test-That 'a last line past a block: whole, no CR, and at most one block more than itself read (T267)' { $got.Line -eq $big -and $got.BytesRead -le ($big.Length + 2 + 65536) }
  $got = Read-LastLine -Path $f2 -MaxBytes 100000
  Test-That 'a last line past -MaxBytes is not read, says why, and the read stops there (T267)' { $null -eq $got.Line -and $got.Why -match 'longer than 100000' -and $got.BytesRead -le 100000 + 1 }
  $f3 = Join-Path $ll 'one.jsonl'; [System.IO.File]::WriteAllText($f3, "only`n`n`r`n")
  Test-That 'trailing line breaks are not a line; a file of one line is that line (T267)' { (Read-LastLine -Path $f3).Line -eq 'only' -and (Read-LastLine -Path $f3 -Block 2).Line -eq 'only' }
  # T267's reader: -MaxBytes holds exactly, for the line and the breaks after it together, at any block
  # size: 100 bytes of them are read (101 with the break before), 101 are not, and no block slips past.
  $f4 = Join-Path $ll 'exact.jsonl'
  [System.IO.File]::WriteAllText($f4, "head`n" + ('e' * 99) + "`n"); $a = Read-LastLine -Path $f4 -MaxBytes 100 -Block 64
  [System.IO.File]::WriteAllText($f4, "head`n" + ('e' * 100) + "`n"); $b = Read-LastLine -Path $f4 -MaxBytes 100 -Block 64
  [System.IO.File]::WriteAllText($f4, ('e' * 100)); $c = Read-LastLine -Path $f4 -MaxBytes 100 -Block 64
  [System.IO.File]::WriteAllText($f4, ('e' * 101)); $d = Read-LastLine -Path $f4 -MaxBytes 100 -Block 64
  Test-That '-MaxBytes exactly: a line and its break of 100 read, of 101 not, a whole file of 100 read and of 101 not, never past 101 bytes (T267''s reader)' {
    $a.Line -eq ('e' * 99) -and $a.BytesRead -eq 101 -and $null -eq $b.Line -and $b.BytesRead -eq 101 -and $b.Why -match 'longer than 100 bytes' -and
      $c.Line -eq ('e' * 100) -and $null -eq $d.Line -and $d.BytesRead -eq 101
  }
  # A run of breaks at the end is bounded the same way: the read stops at -MaxBytes and says so.
  [System.IO.File]::WriteAllText($f4, "x`n" + ("`n" * 300000))
  $e5 = Read-LastLine -Path $f4 -MaxBytes 1000
  Test-That 'a run of trailing breaks past -MaxBytes: not read on, Line null, and why (T267''s reader)' { $null -eq $e5.Line -and $e5.BytesRead -le 1001 -and $e5.Why -match 'more than 1000 bytes of line breaks' }
  # A byte-order mark at the file's start is not part of the line, so the summary still parses.
  [System.IO.File]::WriteAllBytes($f4, [byte[]](0xEF, 0xBB, 0xBF) + [System.Text.Encoding]::UTF8.GetBytes('{"quiet":true}'))
  $g6 = Read-LastLine -Path $f4
  Test-That 'a leading byte-order mark is dropped from the line (T267''s reader)' { $g6.Line -eq '{"quiet":true}' -and ($g6.Line | ConvertFrom-Json).quiet }
  # T266: the bounded wait for a quiet machine, its looks a fixed time apart, over a stand-in machine:
  # busy twice then quiet; and never quiet, giving up at the wait without a look past it.
  $fn = $ast.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Wait-QuietCard' }, $true) | Select-Object -First 1
  Invoke-Expression $fn.Extent.Text
  $script:lookN = 0
  $busyThenQuiet = { $script:lookN++; [pscustomobject]@{ free_gb = 40.0; busy_pct = $(if ($script:lookN -le 2) { 37.0 } else { 3.0 }); card_free_gb = 25.0 } }
  $wq = Wait-QuietCard -MinFreeGb 24 -MinCardFreeGb 22 -MaxBusyPct 15 -WaitSeconds 5 -LookSeconds 0.2 -Look $busyThenQuiet
  Test-That 'busy twice then quiet: quiet at the third look, every look kept with what it saw (T266)' {
    $wq.quiet -and $wq.looks -eq 3 -and $wq.seconds -ge 0.35 -and $wq.seconds -lt 4 -and $wq.seen[0].busy_pct -eq 37 -and -not $wq.seen[0].quiet -and $wq.seen[2].quiet -and $wq.seen[2].card_free_gb -eq 25 -and
      $wq.seen[1].at_s -ge 0.15 -and $wq.needs -match 'at least 24 GB'
  }
  $lowCard = { [pscustomobject]@{ free_gb = 40.0; busy_pct = 0.0; card_free_gb = 12.5 } }
  $wq = Wait-QuietCard -MinFreeGb 24 -MinCardFreeGb 22 -MaxBusyPct 15 -WaitSeconds 1 -LookSeconds 0.3 -Look $lowCard
  Test-That 'never quiet (the card''s memory short): gives up within the wait, four looks 0.3 s apart in one second (T266)' { -not $wq.quiet -and $wq.looks -eq 4 -and $wq.seconds -le 1.5 -and $wq.seen[-1].card_free_gb -eq 12.5 }
  # A look that takes half a second (a loaded machine) keeps the schedule: still four looks in one second.
  $slowLook = { Start-Sleep -Milliseconds 500; [pscustomobject]@{ free_gb = 40.0; busy_pct = 50.0; card_free_gb = 25.0 } }
  $wq = Wait-QuietCard -MinFreeGb 24 -MinCardFreeGb 22 -MaxBusyPct 15 -WaitSeconds 1 -LookSeconds 0.3 -Look $slowLook
  Test-That 'a slow look keeps the looks'' schedule: the count is the wait''s, never the look''s time (T267''s reader)' { -not $wq.quiet -and $wq.looks -eq 4 }
  $noCard = { [pscustomobject]@{ free_gb = 40.0; busy_pct = [double]::NaN; card_free_gb = [double]::NaN } }
  $wq = Wait-QuietCard -MinFreeGb 24 -MinCardFreeGb 22 -MaxBusyPct 15 -WaitSeconds 1 -LookSeconds 0.3 -Look $noCard
  Test-That 'no nvidia-smi: the card is not looked at, as the flight''s own check reads it (T266)' { $wq.quiet -and $wq.looks -eq 1 -and $null -eq $wq.seen[0].busy_pct }
  Test-That 'the gate action waits before the record, and a wait never quiet asks for no lock (T266)' { $src = Get-Content $tool -Raw; $src.IndexOf('$e.quiet_wait = Wait-QuietCard') -gt 0 -and $src.IndexOf('$e.quiet_wait = Wait-QuietCard') -lt $src.IndexOf('$said = @(& $PSCommandPath record @rec') }

  # T262: the limit per pass and statistic over synthetic entries, and (T276) whether a flight flew on a
  # quiet machine by its own summary, as the budgets read theirs. The functions are the tool's own,
  # taken from its text; Format-MachineState is the budgets' library's.
  Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
  foreach ($n in 'Test-OccupancyLimits', 'Get-FlightQuiet') {
    $fn = $ast.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq $n }, $true) | Select-Object -First 1
    Invoke-Expression $fn.Extent.Text
  }
  $lim = '{"frame_ms":5.159,"zones":{"resolve":{"ms":1.999,"issue":21,"warps":17},"trace":{"ms":0.805,"issue":7,"warps":45}}}' | ConvertFrom-Json
  $occOf = { param([double]$frame, $rows) [pscustomobject]@{ state = 'dealt'; frame_ms = $frame; zones = @($rows | ForEach-Object { [pscustomobject]@{ zone = $_[0]; ms = $_[1]; issue = [pscustomobject]@{ p50 = $_[2] }; warps = [pscustomobject]@{ p50 = $_[3] } } }) } }
  $within = & $occOf 4.6 @(@('resolve', 1.8, 25, 20), @('trace', 0.72, 10, 49))
  $slow = & $occOf 4.9 @(@('resolve', 2.1, 18, 20), @('trace', 0.72, 10, 49))
  # Three flights' summaries, the last line of their frame records: quiet, busy, and one with no field.
  $sumOf = { param([string]$name, [string]$summary)
    $p = Join-Path $ll "$name.frames.jsonl"
    [System.IO.File]::WriteAllText($p, ('{"frame":0,"gpu_ms":{"total":4.5}}' + "`n" + $summary + "`n"))
    Get-FlightQuiet -FramesFile $p
  }
  $msOf = { param($c1, $g1, $c2, $g2) '"machine_state":{"start":{"cpu_others_pct":' + $c1 + ',"gpu_util_pct":' + $g1 + ',"session_locked":false},"end":{"cpu_others_pct":' + $c2 + ',"gpu_util_pct":' + $g2 + ',"session_locked":false}}' }
  $qQuiet = & $sumOf 'quiet' ('{"format":"engine.flythrough.v1","quiet":true,' + (& $msOf 3.5 2 4 1) + '}')
  $qBusy = & $sumOf 'busy' ('{"format":"engine.flythrough.v1","quiet":false,' + (& $msOf 32.8 5 8.2 3) + '}')
  $qNone = & $sumOf 'nofield' ('{"format":"engine.flythrough.v1",' + (& $msOf 3.5 2 4 1) + '}')
  $qGone = Get-FlightQuiet -FramesFile (Join-Path $ll 'no-such.frames.jsonl')
  Test-That 'a flight''s quiet is its summary''s field, said as the budgets say it: quiet, busy, absent, unread (T276)' {
    $qQuiet.quiet -and $qQuiet.why -match '^the flight''s summary: quiet, session .*\(start 3\.5% others, GPU 2%; end 4\.0% others, GPU 1%\)' -and
      -not $qBusy.quiet -and $qBusy.why -match '^the flight''s summary: busy, .*start 32\.8% others' -and
      -not $qNone.quiet -and $qNone.why -eq 'the flight''s summary records no quiet field' -and -not $qGone.quiet -and $qGone.why -match 'could not be read'
  }
  $j = Test-OccupancyLimits -Occupancy $within -Limits $lim -Quiet $qQuiet.quiet -QuietWhy $qQuiet.why
  Test-That 'quiet and every pass within its limits: green, nothing over, nothing named (T262, T276)' { $j.state -eq 'green' -and @($j.over).Count -eq 0 -and @($j.falls).Count -eq 0 }
  $j = Test-OccupancyLimits -Occupancy $slow -Limits $lim -Quiet $qQuiet.quiet -QuietWhy $qQuiet.why
  Test-That 'quiet by the summary and a pass past its milliseconds: red, its share under its limit counted with it, not named as a fall (T262, T276)' {
    $j.state -eq 'red' -and (@($j.over) -join '; ') -eq 'resolve 2.100 ms over its 1.999; resolve SM issue 18% under its 21%' -and @($j.falls).Count -eq 0 -and
      $j.why -match '^over on a quiet machine \(the flight''s summary: quiet' -and $j.quiet -and $j.quiet_why -eq $qQuiet.why
  }
  $j = Test-OccupancyLimits -Occupancy $slow -Limits $lim -Quiet $qBusy.quiet -QuietWhy $qBusy.why
  Test-That 'the summary not quiet and over: inconclusive, never red, the summary''s state quoted (T276)' { $j.state -eq 'inconclusive' -and $j.why -match '^over on a machine not known quiet \(the flight''s summary: busy' -and @($j.over).Count -eq 2 }
  $j = Test-OccupancyLimits -Occupancy $slow -Limits $lim -Quiet $qNone.quiet -QuietWhy $qNone.why
  $j2 = Test-OccupancyLimits -Occupancy $slow -Limits $lim
  Test-That 'the summary without the field, or no quiet said at all, and over: inconclusive, never red on a guess (T276)' { $j.state -eq 'inconclusive' -and $j.quiet_why -match 'records no quiet field' -and $j2.state -eq 'inconclusive' }
  $fall = & $occOf 4.6 @(@('resolve', 1.8, 25, 20), @('trace', 0.72, 10, 40))
  $j = Test-OccupancyLimits -Occupancy $fall -Limits $lim -Quiet $true
  Test-That 'a fall in warps at the same milliseconds is named and holds nothing (T262)' { $j.state -eq 'green' -and (@($j.falls) -join ';') -eq 'trace warps in flight 40% under its 45% at the same milliseconds' -and $j.why -match 'named: trace warps' }
  $j = Test-OccupancyLimits -Occupancy (& $occOf 5.3 @(, @('resolve', 1.8, 25, 20))) -Limits $lim -Quiet $true
  Test-That 'the frame past its milliseconds is over; a zone the table lacks is named, not over (T262)' { $j.state -eq 'red' -and (@($j.over) -join ';') -eq 'the frame 5.300 ms over its 5.159' -and (@($j.missing) -join ',') -eq 'trace' -and $j.why -match 'no zone trace' }
  $j = Test-OccupancyLimits -Occupancy ([pscustomobject]@{ state = 'none'; zones = @() }) -Limits $lim
  Test-That 'nothing dealt, or no limits: none (T262)' { $j.state -eq 'none' -and (Test-OccupancyLimits -Occupancy $within -Limits $null).state -eq 'none' }
  # The budget file's own limits hold the seven flights they were set from (T260's three of
  # 2026-12-01, gate b82's of 2026-12-02 at six, the three flights of that night): each green.
  $budgetFile = Join-Path (Split-Path $PSScriptRoot) 'content/budgets/frame-budgets.json'
  $real = @((Get-Content -LiteralPath $budgetFile -Raw | ConvertFrom-Json).occupancy | Where-Object { $_.id -eq 'static-4k-rt-bounce' })[0].limits
  $seven = @(
    @(4.045, @('resolve', 1.639, 26, 20), @('accumulate', 0.701, 54, 53), @('trace', 0.653, 11, 58), @('gi sample', 0.369, 25, 38), @('gi fold', 0.102, 19, 32)),
    @(4.073, @('resolve', 1.633, 26, 20), @('accumulate', 0.700, 53, 52), @('trace', 0.686, 11, 58), @('gi sample', 0.368, 25, 38), @('gi fold', 0.101, 19, 32)),
    @(4.087, @('resolve', 1.641, 26, 20), @('accumulate', 0.751, 48, 48), @('trace', 0.655, 11, 55), @('gi sample', 0.373, 25, 37), @('gi fold', 0.107, 19, 28)),
    @(4.107, @('resolve', 1.628, 26, 20), @('accumulate', 0.795, 48, 50), @('trace', 0.653, 11, 52), @('gi sample', 0.369, 25, 37), @('gi fold', 0.106, 20, 31)),
    @(4.532, @('resolve', 1.763, 25, 20), @('accumulate', 0.893, 46, 47), @('trace', 0.717, 11, 48), @('gi sample', 0.427, 24, 35), @('gi fold', 0.118, 19, 30)),
    @(4.690, @('resolve', 1.817, 24, 20), @('accumulate', 0.940, 44, 45), @('trace', 0.732, 10, 51), @('gi sample', 0.440, 24, 35), @('gi fold', 0.120, 18, 31)),
    @(4.578, @('resolve', 1.787, 25, 20), @('accumulate', 0.909, 45, 46), @('trace', 0.718, 10, 49), @('gi sample', 0.433, 24, 34), @('gi fold', 0.116, 18, 28)))
  $states = @($seven | ForEach-Object { $x = $_; (Test-OccupancyLimits -Occupancy (& $occOf $x[0] @($x | Select-Object -Skip 1)) -Limits $real -Quiet $true).state })
  Test-That 'the budget file''s limits judge each of the seven flights they were set from green even as quiet, every one of five passes named, no CPU rule left (T262, T276)' {
    ($states -join ',') -eq 'green,green,green,green,green,green,green' -and @($real.zones.PSObject.Properties).Count -eq 5 -and $real.frame_ms -gt 4.69 -and -not $real.PSObject.Properties['max_cpu_pct']
  }
  Test-That 'the gate action judges by the flight''s own summary, never the wrapper''s CPU stamps (T276)' { $src = Get-Content $tool -Raw; $src.Contains('$qf = Get-FlightQuiet -FramesFile (Join-Path $dir ''frames.jsonl'')') -and $src -notmatch 'Get-FlightBusy|max_cpu_pct' }

  # T327: an over judged by a pair against the kept binary, on tables: the budgets' rule (ADR-0085)
  # over the occupancy's lines, at the budget file's own pair floor. The functions are the tool's own.
  foreach ($n in 'Get-OccupancyLines', 'Test-OccupancyPair', 'Resolve-OccupancyPairState', 'Get-OccupancyPairHeld', 'Get-OccupancyStepVerdict', 'Format-OccupancyPairRow', 'Invoke-OccupancyPair') {
    $fn = $ast.FindAll({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq $n }, $true) | Select-Object -First 1
    Invoke-Expression $fn.Extent.Text
  }
  $floor = (Get-Content -LiteralPath $budgetFile -Raw | ConvertFrom-Json).tolerance.pair.gpu.median
  $t = { param([double]$resolve, [double]$issue = 25) & $occOf 4.6 @(@('resolve', $resolve, $issue, 20), @('trace', 0.72, 10, 49)) }
  $ln = @(Get-OccupancyLines -Occupancy (& $t 2.1 18) -Limits $lim)
  $lnText = @($ln | ForEach-Object { '{0}/{1}={2}{3}' -f $_.Line, $_.Stat, $_.Value, $(if ($_.Over) { '!' } else { '' }) }) -join ' '
  Test-That 'a pair reads the limits'' lines: the frame and each zone''s ms, a share over only in a zone past its ms (T327)' {
    $lnText -eq 'the frame/ms=4.6 resolve/ms=2.1! resolve/issue=18! resolve/warps=20 trace/ms=0.72 trace/issue=10 trace/warps=49'
  } { $lnText }
  # A pair settles a busy over's inconclusive; a quiet over's red stays red whatever the pair reads
  # (ADR-0085 decision 2; gate-occupancy.md, "What the owner decides about the pair", point 1).
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 1.95), (& $t 2.11)) -Floor $floor
  $fromBusy = Resolve-OccupancyPairState -Before 'inconclusive' -Verdict $j.verdict; $fromQuiet = Resolve-OccupancyPairState -Before 'red' -Verdict $j.verdict
  Test-That 'a line under its limit in either tip flight of the pair is under it: pass, the column green from a busy over, still red from a quiet one (T327)' {
    $j.verdict -eq 'pass' -and @($j.rows).Count -eq 0 -and $fromBusy -eq 'green' -and $fromQuiet -eq 'red'
  } { "verdict $($j.verdict), rows $(@($j.rows).Count), from inconclusive $fromBusy, from red $fromQuiet" }
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $floor -Chain 1 -ChainMost 3
  $pairedRow = if (@($j.rows).Count) { Format-OccupancyPairRow $j.rows[0] } else { '' }
  $fromBusy = Resolve-OccupancyPairState -Before 'inconclusive' -Verdict $j.verdict; $fromQuiet = Resolve-OccupancyPairState -Before 'red' -Verdict $j.verdict
  Test-That 'over in both, steady, the tip within the floor of the kept binary: paired, green from a busy over and red from a quiet one, the row side by side at 3 % + 0.02 ms (T327)' {
    $j.verdict -eq 'paired' -and $fromBusy -eq 'green' -and $fromQuiet -eq 'red' -and @($j.rows).Count -eq 1 -and
      $pairedRow -eq 'resolve ms: previous 2.080, 2.090; tip 2.100, 2.110; tip - previous 0.020, floor 0.083: within'
  } { "verdict $($j.verdict), from inconclusive $fromBusy, from red $fromQuiet, row '$pairedRow'" }
  $heldQuiet = Get-OccupancyPairHeld -Before 'red' -Verdict 'paired'; $heldBusy = Get-OccupancyPairHeld -Before 'inconclusive' -Verdict 'paired'; $heldUnsettled = Get-OccupancyPairHeld -Before 'red' -Verdict 'busy'
  Test-That 'a quiet over''s pass or paired says the column is red because the over was quiet and the merge is the owner''s; nothing else says it (T327)' {
    $heldQuiet -match '^the column stays red: the over was on a quiet machine, which a pair does not turn green .*the pair''s paired is evidence and the merge is the owner''s$' -and
      (Get-OccupancyPairHeld -Before 'red' -Verdict 'pass') -match 'pair''s pass is evidence' -and $heldBusy -eq '' -and $heldUnsettled -eq ''
  } { "red/paired '$heldQuiet'; inconclusive/paired '$heldBusy'; red/busy '$heldUnsettled'" }
  # The step's state and its chains over entries as the gate action holds them: a quiet red whose pair
  # read paired stays red and writes no chain; a busy over whose pair read paired is green and its
  # chain one more than the kept binary's; the step red when either flight is.
  $entryOf = { param([string]$id, [string]$before, [string]$verdict, [int]$chain)
    [ordered]@{ id = $id; limits = [ordered]@{ state = $before }; pair = [ordered]@{ verdict = $verdict; chain = $chain; state_before = $before; state = (Resolve-OccupancyPairState -Before $before -Verdict $verdict) } } }
  $svQuiet = Get-OccupancyStepVerdict -Entries @(& $entryOf 'quiet' 'red' 'paired' 1)
  $svBusy = Get-OccupancyStepVerdict -Entries @(& $entryOf 'busy' 'inconclusive' 'paired' 1)
  $svBoth = Get-OccupancyStepVerdict -Entries @((& $entryOf 'quiet' 'red' 'paired' 1), (& $entryOf 'busy' 'inconclusive' 'paired' 2), [ordered]@{ id = 'within'; limits = [ordered]@{ state = 'green' }; pair = $null })
  $svText = { param($sv) "state $($sv.state), chains {$(@($sv.pair_chains.Keys | ForEach-Object { "${_}=$($sv.pair_chains[$_])" }) -join ',')}" }
  Test-That 'a quiet red with a paired pair stays red and writes no chain; a busy over with a paired pair goes green with its chain one more (T327)' {
    (& $svText $svQuiet) -eq 'state red, chains {}' -and (& $svText $svBusy) -eq 'state green, chains {busy=2}' -and (& $svText $svBoth) -eq 'state red, chains {busy=3}'
  } { "quiet: $(& $svText $svQuiet); busy: $(& $svText $svBusy); both: $(& $svText $svBoth)" }
  $svBusyPassed = Get-OccupancyStepVerdict -Entries @(& $entryOf 'busy' 'inconclusive' 'pass' 1)
  $svBusyOver = Get-OccupancyStepVerdict -Entries @(& $entryOf 'busy' 'inconclusive' 'pair-over' 0)
  $svBusyUnsettled = Get-OccupancyStepVerdict -Entries @(& $entryOf 'busy' 'inconclusive' 'busy' 0)
  Test-That 'a busy over settled by its pair: pass green with no chain (under by a flight of its own), pair-over red, unsettled inconclusive (T327)' {
    (& $svText $svBusyPassed) -eq 'state green, chains {}' -and (& $svText $svBusyOver) -eq 'state red, chains {}' -and (& $svText $svBusyUnsettled) -eq 'state inconclusive, chains {}'
  } { "pass: $(& $svText $svBusyPassed); pair-over: $(& $svText $svBusyOver); busy: $(& $svText $svBusyUnsettled)" }
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 1.90), (& $t 1.91)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $floor
  Test-That 'steady and the tip dearer than the floor: pair-over, red even from a busy over''s inconclusive (T327)' {
    $j.verdict -eq 'pair-over' -and (Resolve-OccupancyPairState -Before 'inconclusive' -Verdict $j.verdict) -eq 'red' -and $j.rows[0].State -eq 'dearer' -and
      (Format-OccupancyPairRow $j.rows[0]) -eq 'resolve ms: previous 1.900, 1.910; tip 2.100, 2.110; tip - previous 0.200, floor 0.077: dearer'
  }
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 1.90), (& $t 2.10)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $floor
  Test-That 'the kept binary''s two flights apart by more than the floor: unsteady, busy, and the limit''s state stands (T327)' {
    $j.verdict -eq 'busy' -and $j.why -eq 'the pair cannot settle it: resolve ms unsteady' -and (Resolve-OccupancyPairState -Before 'red' -Verdict $j.verdict) -eq 'red' -and
      (Resolve-OccupancyPairState -Before 'inconclusive' -Verdict $j.verdict) -eq 'inconclusive'
  }
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08 18), (& $t 2.09 18)) -Tip @((& $t 2.10 18), (& $t 2.11 17)) -Floor $floor
  Test-That 'a share has no floor in the budget file: unpaired, its difference said, so the pair cannot settle it (T327)' {
    $j.verdict -eq 'busy' -and $j.why -eq 'the pair cannot settle it: resolve issue unpaired' -and
      (Format-OccupancyPairRow @($j.rows | Where-Object { $_.Stat -eq 'issue' })[0]) -eq 'resolve issue: previous 18.000, 18.000; tip 18.000, 17.000; tip - previous -0.500, floor n/a: unpaired'
  }
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $floor -Chain 3 -ChainMost 3
  $j0 = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $floor -Chain 0 -ChainMost 0
  Test-That 'a chain of pairs has an end: a kept binary resting on chain_most pairs pairs nothing more, and a file with no chain_most pairs nothing, as the budgets'' (T327)' {
    $j.verdict -eq 'busy' -and $j.why -match 'rests on 3 pairs in a row, the chain''s end \(tolerance\.pair\.chain_most 3\)' -and $j.rows[0].State -eq 'within' -and
      $j0.verdict -eq 'busy' -and $j0.why -match 'chain_most 0'
  } { "chain 3 of 3: $($j.verdict) '$($j.why)'; chain 0 of 0: $($j0.verdict) '$($j0.why)'" }
  # A line one tip flight lacks is not under its limit there (the budgets' reading): a zone over in tip 1
  # and absent from tip 2's table is a row with one tip number, unpaired, and the pair cannot settle it.
  $tipLacks = & $occOf 4.6 @(, @('trace', 0.72, 10, 49))
  $jl = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 2.10), $tipLacks) -Floor $floor -ChainMost 3
  $jl2 = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @($tipLacks, (& $t 2.10)) -Floor $floor -ChainMost 3
  Test-That 'a zone over in one tip flight and absent from the other is not under: unpaired, busy, in either order (T327)' {
    $jl.verdict -eq 'busy' -and $jl.why -eq 'the pair cannot settle it: resolve ms unpaired' -and @($jl.rows[0].Tip).Count -eq 1 -and
      $jl2.verdict -eq 'busy' -and $jl2.why -eq 'the pair cannot settle it: resolve ms unpaired'
  } { "tip 2 lacks it: $($jl.verdict) '$($jl.why)'; tip 1 lacks it: $($jl2.verdict) '$($jl2.why)'" }
  $j = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), $null) -Tip @((& $t 2.10), $null) -Floor $floor
  $j2 = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $floor -Sessions @('unlocked', 'unlocked', 'locked', 'unlocked')
  $j3 = Test-OccupancyPair -Limits $lim -Kept @((& $t 2.08), (& $t 2.09)) -Tip @((& $t 2.10), (& $t 2.11)) -Floor $null
  Test-That 'a pair not read: a flight with no table, flights in two session states, no floor in the budget file: busy, saying which (T327)' {
    $j.verdict -eq 'busy' -and $j.why -eq 'the pair is not read: previous-2, tip-2 recorded no table' -and
      $j2.verdict -eq 'busy' -and $j2.why -eq 'the pair is not read: its flights'' session states are unlocked, unlocked, locked, unlocked, not one known state' -and
      $j3.verdict -eq 'busy' -and $j3.rows[0].State -eq 'unpaired'
  }
  # The kept binary is read as the budgets read it (Read-KeptBinary): no record, a record whose budgets
  # were not green, an engine-view that is not the bytes it names; none flies anything, each leaves the
  # limit's state and says why.
  $kd = Join-Path $root 'kept'; New-Item -ItemType Directory -Force $kd | Out-Null
  [IO.File]::WriteAllBytes((Join-Path $kd 'engine-view.exe'), [byte[]](1, 2, 3))
  $sha = (Get-FileHash -LiteralPath (Join-Path $kd 'engine-view.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
  $pNone = Invoke-OccupancyPair -Id 'o' -Dir (Join-Path $root 'pair-none') -Before 'red' -KeptDir $kd
  Set-Content -LiteralPath (Join-Path $kd 'kept.json') ('{"format":"engine.kept-binary.v1","commit":"abc","batch":"b0","engine_view_sha256":"' + $sha + '","budgets":{"state":"red","rests_on":["front"],"pair_chains":{}}}')
  $pRed = Invoke-OccupancyPair -Id 'o' -Dir (Join-Path $root 'pair-red') -Before 'red' -KeptDir $kd
  Set-Content -LiteralPath (Join-Path $kd 'kept.json') ('{"format":"engine.kept-binary.v1","commit":"abc","batch":"b0","engine_view_sha256":"00' + $sha.Substring(2) + '","budgets":{"state":"green","rests_on":["front"],"pair_chains":{}}}')
  $pSha = Invoke-OccupancyPair -Id 'o' -Dir (Join-Path $root 'pair-sha') -Before 'inconclusive' -KeptDir $kd
  Test-That 'a kept binary that is no reference flies nothing and leaves the limit''s state, saying why (T327)' {
    $pNone.state -eq 'red' -and $pNone.verdict -eq 'busy' -and $pNone.why -match '^not paired: no kept\.json in ' -and @($pNone.flights).Count -eq 0 -and
      $pRed.state -eq 'red' -and $pRed.why -match "had budgets 'red', not green" -and
      $pSha.state -eq 'inconclusive' -and $pSha.why -match 'not the 00' -and -not (Test-Path -LiteralPath (Join-Path $root 'pair-red'))
  }
  # T328: a binary the budgets would pair against (its budgets green, its bytes the record's) is still
  # no reference for this pair when its gate held the occupancy column red, or when its record keeps
  # no column (written before T328). Each would otherwise fly: a refusal is the only way out here
  # that writes no pair folder. The wait is a stand-in machine that is never quiet, so a refusal taken
  # out flies nothing either: each flight reads `not run` after one look and the case goes red on the
  # folders and flights it leaves (a throw past them is caught and read as red too).
  $neverQuiet = @{ MinFreeGb = 24; MinCardFreeGb = 22; MaxBusyPct = 15; WaitSeconds = 0; LookSeconds = 1
                   Look = { [pscustomobject]@{ free_gb = 1.0; busy_pct = 99.0; card_free_gb = 1.0 } } }
  $pairOf = { param([string]$dir) try { Invoke-OccupancyPair -Id 'o' -Dir (Join-Path $root $dir) -Before 'inconclusive' -KeptDir $kd -Wait $neverQuiet }
              catch { [pscustomobject]@{ state = 'threw'; verdict = 'threw'; why = "$($_.Exception.Message)"; flights = @('threw') } } }
  $keptOk = '{"format":"engine.kept-binary.v1","commit":"abc","batch":"b0","engine_view_sha256":"' + $sha + '","budgets":{"state":"green","rests_on":["front"],"pair_chains":{}}'
  Set-Content -LiteralPath (Join-Path $kd 'kept.json') ($keptOk + ',"occupancy":{"recorded":"yes","state":"red"}}')
  $pOccRed = & $pairOf 'pair-occ-red'
  Set-Content -LiteralPath (Join-Path $kd 'kept.json') ($keptOk + '}')
  $pOccNone = & $pairOf 'pair-occ-none'
  Test-That 'a kept binary merged past an occupancy red, or whose record keeps no occupancy column, flies nothing for this pair and says why (T328)' {
    $pOccRed.state -eq 'inconclusive' -and $pOccRed.verdict -eq 'busy' -and $pOccRed.why -match '^not paired: .*had its occupancy column red' -and
      @($pOccRed.flights).Count -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $root 'pair-occ-red')) -and
      $pOccNone.state -eq 'inconclusive' -and $pOccNone.why -match '^not paired: .*records no occupancy column' -and
      @($pOccNone.flights).Count -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $root 'pair-occ-none'))
  } { "red: $($pOccRed.why)"; "none: $($pOccNone.why)" }
  $src = Get-Content $tool -Raw
  $srcNeeds = @("if (`$Previous -and `$e.limits.state -in 'red', 'inconclusive') {", "`$e.pair.verdict -eq 'paired' -and `$e.pair.state -eq 'green'",
    "`$r.EngineArgs = @(`$Rec.EngineArgs) + @('--ddc', (Join-Path `$Repo 'ddc'))", "`$sv = Get-OccupancyStepVerdict -Entries @(`$all.entries)",
    "`$held = Get-OccupancyPairHeld -Before `$Before -Verdict `$j.verdict")
  Test-That 'the gate action pairs an over, and only an over, against -Previous, judges the step and its chains by Get-OccupancyStepVerdict, and says a quiet over''s held red (T327)' {
    @($srcNeeds | Where-Object { -not $src.Contains($_) }).Count -eq 0
  } { @($srcNeeds | Where-Object { -not $src.Contains($_) } | ForEach-Object { "missing from the tool: $_" }) }

  Test-That 'record reads the summary with it, never Get-Content -Tail (T267)' { $src = Get-Content $tool -Raw; $src -match '\(Read-LastLine -Path "\$Out\\frames\.jsonl"\)\.Line' -and $src -notmatch 'frames\.jsonl"\s+-Tail' }
  # T287: what record does after the flight is timed from before the summary's read to after the
  # board's power, and kept in state.txt (record flies engine-view, so the text is what a case holds).
  Test-That 'record times its work after the flight and keeps the seconds in state.txt (T287)' {
    $src = Get-Content $tool -Raw
    $a = $src.IndexOf('$reduce = [Diagnostics.Stopwatch]::StartNew()'); $b = $src.IndexOf('$summaryLine = if (Test-Path "$Out\frames.jsonl")'); $c = $src.IndexOf('$power | ConvertTo-Json -Depth 4 | Set-Content "$Out\power.json"')
    $d = $src.IndexOf('$reduced = ''reduced in {0:F1} s after the flight'); $e = $src.IndexOf('if (Test-Path "$Out\state.txt") { $reduced | Add-Content "$Out\state.txt" }')
    $a -gt 0 -and $a -lt $b -and $b -lt $c -and $c -lt $d -and $d -lt $e
  }
  Test-That 'no child was lost after the last check above' { $true }
}
finally {
  if ($KeepTemp) { Write-Host "kept $root" } else { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }
}

if ($failures.Count) {
  Write-Host "gpu-pass-metrics.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "gpu-pass-metrics.Tests: all $checks checks passed"
