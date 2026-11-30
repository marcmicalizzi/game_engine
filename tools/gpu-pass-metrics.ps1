#requires -Version 7
<#
.SYNOPSIS
  The frame's GPU metrics split by render-graph pass, from one Nsight Systems capture (roadmap R219).

.DESCRIPTION
  Who may run it, and what it needs from the machine (2026-11-30). The GPU's performance counters
  are open to all users on this machine: the owner opened them on his own decision on 2026-11-30
  and said an agent may run Nsight as needed, so `record` no longer checks for elevation and an
  agent may make a capture. This tool and its pages never ask anyone to open the counters, to
  elevate, to write a registry key or to change a driver setting (on 2026-11-24 the control
  panel's counter switch reset the owner's display driver about fifty times).
  What an unelevated capture cannot do: nsys installs its Vulkan layer by writing the layer's
  manifest into the registry before it starts the application, and an unelevated `--trace=vulkan`
  stops there, before engine-view starts ("Failed to register Vulkan extension JSON file(s). This
  operation requires registry writing permissions.", 2026-11-30). The metrics alone are read
  unelevated; the pass labels need that trace. `record` reports either refusal in nsys's own
  words and exits 4. Whether an elevated run's registration lets later unelevated runs through is
  not known (docs/experiments/frame-waits-on-the-card.md §4).

  Two actions:

  record  Flies engine-view offscreen along a camera path under Nsight Systems with the Vulkan
          trace (each command buffer's GPU workload and the debug-utils labels on the CPU and GPU
          rows) and the GPU metrics sampled on the device (GB20x's general set: SMs active, SM
          issue, warps in flight by kind, DRAM read and write, PCIe), engine-view's render graph
          labelling every pass with its name (`renderer.graph.labels=true`, R219) and writing its
          own frame records (`--benchmark`) beside, so the reader can hold the capture's per-pass
          GPU times against the engine's own timer. The command is written to `record.ps1` in the
          output folder (which refuses to start a flight without `--offscreen`) and run under the
          machine-wide GPU lock (tools/gpu-lock.ps1). nsys is told never to end engine-view
          (`--kill=false`): size the flight (`--repeat`, `--warmup`) to end inside -Delay +
          -Duration and the profile ends when it does.

  read    Reads a recorded folder (no device): exports the report with Nsight's own `nsys export
          --type jsonlines` (2026.1 and later) and `nsys stats --report vulkan_gpu_marker_sum`,
          then joins every GPU metric sample to the pass labels whose GPU ranges hold it, and
          prints per pass: its share of the labelled GPU time, its milliseconds a frame, the
          median and 90th percentile of SM issue and of warps in flight (the three kinds summed,
          as a share of the SMs' warp slots; pixel and compute beside), unallocated warps where
          the metric set has them, SMs active, DRAM read and write, and the sampling instants
          that fell in it. An instant that falls in no label (between passes, or in another
          process's work) is counted as `(none)`. About 40 s for five seconds of metrics at 2 kHz.

  What the join rests on:
  - GPU metrics are device-wide samples: they know no process, context or pass. The join is by
    time alone, so it is a pass's average over the samples inside its GPU range; a range shorter
    than the sample period (500 us at 2 kHz) gets few or no samples and is reported with its
    count. Another program drawing on the card at the same time puts its work in the samples:
    read the card's load before a capture, and do not interpret one taken beside another
    program's frames. Passes that overlap on the GPU (the render graph lets passes without a
    dependency run together) give a sample to every range that holds it; `-Serialize` records a
    full barrier before every pass (`renderer.graph.serialize`, R186) so nothing overlaps, at the
    price of the overlap's time — fly once each way when that matters.
  - The GPU rows of Vulkan labels are measured by timestamps the driver inserts, and NVIDIA's own
    forum has reports (2025, and 2026.3.1) of GPU label ranges that overlap or end early around
    ray-tracing work. So the reader also prints, per bucket of the engine's own `gpu_ms` from the
    same flight's frame records, the labels named for it: a bucket whose two times disagree by
    more than a fifth is marked, and its passes' metrics are not to be trusted.
  - The export's shape, read from 2026.6.1's own export on 2026-11-30 (a metrics-only capture):
    one JSON object a line, its table named by a "table" field. GPU_METRICS (timestamp, metricId,
    typeId, value; timestamps in ns from the session's start, every metric of a sample at one
    timestamp), TARGET_INFO_GPU_METRICS (metricId, metricName, typeId), StringIds (id, value). The
    labels' GPU ranges are VULKAN_WORKLOAD rows carrying a textId, which is what Nsight's own
    vulkan_gpu_marker_sum report sums; that table has not been seen in an export from this
    machine yet (the Vulkan trace above). Where a table is missing the reader prints every table
    it found with its columns and exits 3, naming what is missing.

.EXAMPLE
  # The desert's shake-down shape (2026-11-30): load about 14 s, 2.5 ms a frame offscreen at 4K.
  pwsh tools/gpu-pass-metrics.ps1 record -Exe <engine-view.exe> -Out <dir outside the tree> `
    -CameraPath <walk-path.json> -Delay 24 -Duration 40 -EngineArgs @('--scene', '<scene.json>', '--repeat', '10', ...)
  pwsh tools/gpu-pass-metrics.ps1 read -Out <dir>
#>
param(
  [Parameter(Position = 0, Mandatory)][ValidateSet('record', 'read')][string]$Action,
  [Parameter(Mandatory)][string]$Out,
  [string]$Exe = '',
  [string]$CameraPath = '',
  [string[]]$EngineArgs = @(),
  [string]$Nsys = '',
  [string]$MetricSet = '',
  [int]$Frequency = 2000,
  [int]$Delay = 150,
  [int]$Duration = 60,
  [switch]$Serialize,
  [switch]$NoLock,
  [switch]$JsonlOnly   # read: the export (profile.jsonl) is already made; no nsys command runs
)
$ErrorActionPreference = 'Stop'

function Find-Nsys {
  if ($Nsys) { return $Nsys }
  $roots = @("$env:ProgramFiles\NVIDIA Corporation")
  $found = Get-ChildItem $roots -Directory -Filter 'Nsight Systems *' -ErrorAction SilentlyContinue |
    Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName 'target-windows-x64\nsys.exe' } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
  if (-not $found) { throw 'nsys.exe not found under Program Files\NVIDIA Corporation; pass -Nsys' }
  return $found
}

if ($Action -eq 'record') {
  if (-not $Exe -or -not (Test-Path $Exe)) { throw "-Exe: engine-view.exe not found ($Exe)" }
  if (-not $CameraPath -or -not (Test-Path $CameraPath)) { throw "-CameraPath not found ($CameraPath)" }
  $nsys = Find-Nsys
  $Exe = (Resolve-Path $Exe).Path; $CameraPath = (Resolve-Path $CameraPath).Path
  New-Item -ItemType Directory -Force $Out | Out-Null
  $Out = (Resolve-Path $Out).Path
  $view = @($EngineArgs) + @('--offscreen', '--audio', 'off', '--camera-path', $CameraPath,
    '--tunable', 'renderer.graph.labels=true', '--benchmark', "$Out\frames.jsonl", '--report', "$Out\report.json")
  if ($Serialize) { $view += @('--tunable', 'renderer.graph.serialize=true') }
  # --kill=false: nsys never ends engine-view. The flight is sized to end by itself inside
  # -Delay + -Duration (the path, --warmup and --repeat), and the profile ends when it exits.
  $prof = @('profile', '--trace=vulkan', '--vulkan-gpu-workload=individual', '--sample=none', '--cpuctxsw=none',
    '--gpu-metrics-devices=0', "--gpu-metrics-frequency=$Frequency", "--delay=$Delay", "--duration=$Duration",
    '--kill=false', '--force-overwrite=true', '-o', "$Out\profile")
  if ($MetricSet) { $prof += "--gpu-metrics-set=$MetricSet" }
  $all = $prof + @($Exe) + $view
  $all | Set-Content "$Out\arguments.txt"
  & $nsys --version | Set-Content "$Out\nsys-version.txt"
  & nvidia-smi --query-gpu=name,driver_version,clocks.max.sm,power.limit --format=csv | Set-Content "$Out\gpu.txt"
  # The command goes to a wrapper script in the output folder rather than onto gpu-lock.ps1's -Exec
  # line: quoted arguments inside -Exec break on this machine (2026-11-30), and a file runs as written.
  # The wrapper refuses to start a flight that would open a window, and after nsys returns waits for
  # an engine-view it started that is still running, so the lock is never released under a flight.
  $lit = { param($s) "'" + ($s -replace "'", "''") + "'" }
  $wrapper = Join-Path $Out 'record.ps1'
  @(
    '# Written by tools/gpu-pass-metrics.ps1 record; runs one Nsight capture of one engine-view flight.'
    '$ErrorActionPreference = ''Stop'''
    ('$nsys = ' + (& $lit $nsys))
    ('$exe = ' + (& $lit $Exe))
    ('$out = ' + (& $lit $Out))
    ('$argv = @(' + (($all | ForEach-Object { & $lit $_ }) -join ', ') + ')')
    'if ($argv -notcontains ''--offscreen'') { Write-Error ''refused: the flight is not --offscreen''; exit 2 }'
    '$t0 = Get-Date'
    '& $nsys @argv 1> (Join-Path $out ''stdout.log'') 2> (Join-Path $out ''stderr.log'')'
    '$code = $LASTEXITCODE'
    'Get-Process engine-view -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe -and $_.StartTime -ge $t0 } | Wait-Process'
    'exit $code'
  ) | Set-Content $wrapper
  $exec = 'pwsh -NoProfile -File ' + $(if ($wrapper -match '\s') { & $lit $wrapper } else { $wrapper })
  if ($NoLock) { pwsh -NoProfile -File $wrapper }
  else {
    $lock = Join-Path $PSScriptRoot 'gpu-lock.ps1'
    pwsh -NoProfile -File $lock run -Minutes ([math]::Ceiling(($Delay + $Duration) / 60) + 5) `
      -Purpose 'R219: the per-pass GPU metrics under Nsight' -Exec $exec
  }
  $code = $LASTEXITCODE
  # Two things the capture needs are the machine's to give, and this tool never asks for either.
  # - The GPU's performance counters: the owner opened them to all users on this machine on his own
  #   decision (2026-11-30), and a metrics-only capture reads them without elevation since.
  # - The Vulkan trace: nsys installs its Vulkan layer by writing the layer's manifest into the
  #   registry before it starts the application, which an unelevated process may not do. On
  #   2026-11-30 an unelevated `nsys profile --trace=vulkan` stopped there, before engine-view
  #   started: "Failed to register Vulkan extension JSON file(s). This operation requires registry
  #   writing permissions." Without the layer there are no pass labels and nothing to join.
  # Either refusal ends the record with exit 4 and nsys's own words; no agent elevates, writes a
  # registry key or changes a driver setting to get past it.
  $log = (Get-Content "$Out\stdout.log", "$Out\stderr.log" -Raw -ErrorAction SilentlyContinue) -join "`n"
  $denied = $log -match 'ERR_NVGPUCTRPERM|GPU performance counters|insufficient privilege|permission to access|requires administrator|registry writing permissions'
  if ($denied) {
    "record: nsys refused for want of a permission; what it printed:"
    ($log -split "`n" | Where-Object { $_ -match 'ERR_|counter|privilege|permission|administrator|registry' }) | Select-Object -First 12
    'This tool never asks for elevation, a registry write or a driver setting: hand the output back as it is.'
    exit 4
  }
  if (-not (Test-Path "$Out\profile.nsys-rep")) { "record: exit $code and no profile.nsys-rep in $Out"; exit $(if ($code) { $code } else { 5 }) }
  "record: exit $code; $Out holds profile.nsys-rep, frames.jsonl, report.json, arguments.txt, record.ps1; read it with: gpu-pass-metrics.ps1 read -Out $Out"
  exit $code
}

# ---- read ----
$nsys = if ($JsonlOnly) { '' } else { Find-Nsys }
$rep = Join-Path $Out 'profile.nsys-rep'
if (-not $JsonlOnly -and -not (Test-Path $rep)) { throw "no profile.nsys-rep in $Out" }
$jl = Join-Path $Out 'profile.jsonl'
if (-not (Test-Path $jl)) {
  & $nsys export --type jsonlines --force-overwrite=true -o $jl $rep
  if ($LASTEXITCODE) { throw "nsys export --type jsonlines failed ($LASTEXITCODE)" }
}
if (-not $JsonlOnly) { & $nsys stats --report vulkan_gpu_marker_sum --format csv --force-overwrite=true -o (Join-Path $Out 'stats') $rep | Out-Null }

# One pass over the export. Read from Nsight Systems 2026.6.1's own export on 2026-11-30: every
# line is one row of the report's SQLite tables as a JSON object, its table named by a "table" field
# and its columns beside it. What the join reads:
# - GPU_METRICS (timestamp, metricId, typeId, value; timestamp in ns from the session's start): one
#   row per metric per sample, every metric of a sample at the same timestamp;
# - TARGET_INFO_GPU_METRICS (metricId, metricName, typeId): the metric names, per device (typeId);
# - VULKAN_WORKLOAD (start, end, textId): the GPU's workloads, and a row with a textId is a debug
#   label's GPU range — the rows Nsight's own vulkan_gpu_marker_sum report sums (its query, in the
#   installed reports/vulkan_gpu_marker_sum.py); a row with no textId (absent or null) is a command
#   buffer's workload, not a label;
# - StringIds (id, value): the label's text.
# Every other table is counted with its columns, for the report of what is missing.
$tables = [ordered]@{}
$strings = @{}; $names = @{}; $metricIndex = @{}
$ts = [Collections.Generic.List[long]]::new(); $ms = [Collections.Generic.List[int]]::new(); $vs = [Collections.Generic.List[double]]::new()
$labels = [Collections.Generic.List[object]]::new(); $workloads = 0
$tmp = [Text.Json.JsonElement]::new()   # typed, so TryGetProperty's out parameter binds
function Has($o, $k) { return $o.TryGetProperty($k, [ref]$script:tmp) -and $script:tmp.ValueKind -ne [Text.Json.JsonValueKind]::Null }
$rx = [Text.RegularExpressions.RegexOptions]::Compiled
$reTs = [regex]::new('"timestamp":(-?\d+)', $rx); $reId = [regex]::new('"metricId":(\d+)', $rx)
$reVal = [regex]::new('"value":(-?[0-9.]+(?:[eE][-+]?\d+)?)', $rx); $reType = [regex]::new('"typeId":(\d+)', $rx)
$metricRow = '"table":"GPU_METRICS"'; $seenMetricRow = $false; $metricRows = 0
$reader = [IO.StreamReader]::new($jl)
while ($null -ne ($line = $reader.ReadLine())) {
  if ($line.Length -lt 2) { continue }
  if ($seenMetricRow -and $line.Contains($metricRow)) {
    # The bulk of the export (29 rows a sample on GB20x, 2,000 samples a second): read by four
    # compiled patterns rather than a JSON parse and with no function call, which is many times
    # dearer in a PowerShell loop.
    $metricRows++
    $a = $reTs.Match($line); $b = $reId.Match($line); $c = $reVal.Match($line)
    if ($a.Success -and $b.Success -and $c.Success) {
      $d = $reType.Match($line); $id = $(if ($d.Success) { $d.Groups[1].Value } else { '' }) + '/' + $b.Groups[1].Value
      if (-not $metricIndex.ContainsKey($id)) { $metricIndex[$id] = $metricIndex.Count }
      $ts.Add([long]$a.Groups[1].Value); $ms.Add($metricIndex[$id]); $vs.Add([double]::Parse($c.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture))
    }
    continue
  }
  $i = $line.IndexOf('"table":"')
  $t = if ($i -lt 0) { '(untagged)' } else { $line.Substring($i + 9, $line.IndexOf('"', $i + 9) - $i - 9) }
  $known = $tables.Contains($t)
  if (-not $known) { $tables[$t] = @{ count = 0; columns = @() } }
  $tables[$t].count++
  if ($known -and $t -notin 'TARGET_INFO_GPU_METRICS', 'StringIds', 'VULKAN_WORKLOAD') { continue }
  if ($t -eq 'GPU_METRICS') { $seenMetricRow = $true; $metricRows++ }   # the first is parsed whole, for its columns
  $doc = [Text.Json.JsonDocument]::Parse($line); $o = $doc.RootElement
  if (-not $known) { $tables[$t].columns = @($o.EnumerateObject() | ForEach-Object Name) }
  switch ($t) {
    'GPU_METRICS' {
      if ((Has $o 'timestamp') -and (Has $o 'metricId') -and (Has $o 'value')) {
        $dev = if (Has $o 'typeId') { $tmp.ToString() } else { '' }
        $id = "$dev/" + $o.GetProperty('metricId').ToString()
        if (-not $metricIndex.ContainsKey($id)) { $metricIndex[$id] = $metricIndex.Count }
        $ts.Add($o.GetProperty('timestamp').GetInt64()); $ms.Add($metricIndex[$id]); $vs.Add($o.GetProperty('value').GetDouble())
      }
    }
    'TARGET_INFO_GPU_METRICS' {
      if ((Has $o 'metricId') -and (Has $o 'metricName')) {
        $dev = if (Has $o 'typeId') { $tmp.ToString() } else { '' }
        $names["$dev/" + $o.GetProperty('metricId').ToString()] = $o.GetProperty('metricName').GetString()
      }
    }
    'StringIds' { if ((Has $o 'id') -and (Has $o 'value')) { $strings[$o.GetProperty('id').ToString()] = $o.GetProperty('value').GetString() } }
    'VULKAN_WORKLOAD' {
      if ((Has $o 'textId') -and (Has $o 'start') -and (Has $o 'end')) {
        $labels.Add(@($o.GetProperty('start').GetInt64(), $o.GetProperty('end').GetInt64(), $o.GetProperty('textId').ToString()))
      } else { $workloads++ }
    }
  }
  $doc.Dispose()
}
$reader.Close()
if ($tables.Contains('GPU_METRICS')) { $tables['GPU_METRICS'].count = $metricRows }
$missing = @()
if (-not $tables.Contains('TARGET_INFO_GPU_METRICS')) { $missing += 'GPU metrics (no TARGET_INFO_GPU_METRICS: the capture sampled none; were the counters readable?)' }
elseif ($ts.Count -eq 0) { $missing += 'GPU metric samples (GPU_METRICS rows with timestamp, metricId, value)' }
if (-not $tables.Contains('VULKAN_WORKLOAD')) { $missing += 'the Vulkan trace (no VULKAN_WORKLOAD table: the capture was made without --trace=vulkan, or nsys could not install its layer)' }
elseif ($labels.Count -eq 0) { $missing += "the render graph's labels on the GPU (VULKAN_WORKLOAD rows with a textId; $workloads workloads had none: was renderer.graph.labels on, and the device's debug_labels?)" }
if ($missing.Count -gt 0) {
  'The export does not hold what the join needs. Missing: ' + ($missing -join '; ')
  'Tables found (rows, columns):'
  foreach ($k in $tables.Keys) { "  {0} ({1}): {2}" -f $k, $tables[$k].count, ($tables[$k].columns -join ', ') }
  exit 3
}
$metricName = @{}; foreach ($kv in $metricIndex.GetEnumerator()) { $metricName[$kv.Value] = $(if ($names.ContainsKey($kv.Key)) { $names[$kv.Key] } else { "metric $($kv.Key)" }) }
$ranges = @($labels | ForEach-Object { [pscustomobject]@{ start = $_[0]; end = $_[1]; text = $(if ($strings.ContainsKey($_[2])) { $strings[$_[2]] } else { "string $($_[2])" }) } } | Sort-Object start)
"labels: $($ranges.Count) GPU ranges of $(@($ranges.text | Select-Object -Unique).Count) passes, $workloads unlabelled workloads; $($ts.Count) metric rows of $($metricIndex.Count) metrics"

# The columns a pass is read by. Warps in flight is the sum of the three kinds the set samples
# (vertex/tess/geometry, pixel, compute), each a share of the SMs' warp slots; GB20x's general set
# carries no unallocated-warps metric, and its column reads n/a where the set has none.
function Find-Metric($pattern) { foreach ($kv in $metricName.GetEnumerator()) { if ($kv.Value -match $pattern) { return $kv.Key } }; return -1 }
$col = [ordered]@{
  issue   = Find-Metric '^SM Issue \[Throughput %\]'
  vtg     = Find-Metric '^Vertex/Tess/Geometry Warps in Flight \[Throughput %\]'
  pixel   = Find-Metric '^Pixel Warps in Flight \[Throughput %\]'
  compute = Find-Metric '^Compute Warps in Flight \[Throughput %\]'
  unal    = Find-Metric 'Unallocated Warps.*\[Throughput %\]'
  active  = Find-Metric '^SMs Active \[Throughput %\]'
  dread   = Find-Metric '^DRAM Read Bandwidth \[Throughput %\]'
  dwrite  = Find-Metric '^DRAM Write Bandwidth \[Throughput %\]'
}
$warpIdx = @($col.vtg, $col.pixel, $col.compute | Where-Object { $_ -ge 0 })
$nCols = $metricIndex.Count + 1; $warpCol = $metricIndex.Count   # one derived column: all warps in flight

# The join: the samples grouped by time (one group a sampling instant), every group to every label
# range holding it ([start, end)), sweeping both in time order.
$order = [int[]](0..($ts.Count - 1)); $keys = $ts.ToArray(); [Array]::Sort($keys, $order)
$acc = @{}    # pass -> list of double[] (one per sampling instant)
$time = @{}; $count = @{}
foreach ($r in $ranges) { $time[$r.text] = $time[$r.text] + ($r.end - $r.start); $count[$r.text] = $count[$r.text] + 1 }
$open = [Collections.Generic.List[object]]::new(); $ri = 0
$i = 0
while ($i -lt $order.Length) {
  $t = $keys[$i]
  $row = [double[]]::new($nCols); for ($c = 0; $c -lt $nCols; $c++) { $row[$c] = [double]::NaN }
  while ($i -lt $order.Length -and $keys[$i] -eq $t) { $row[$ms[$order[$i]]] = $vs[$order[$i]]; $i++ }
  $w = 0.0; foreach ($c in $warpIdx) { if (-not [double]::IsNaN($row[$c])) { $w += $row[$c] } }; $row[$warpCol] = $w
  while ($ri -lt $ranges.Count -and $ranges[$ri].start -le $t) { $open.Add($ranges[$ri]); $ri++ }
  for ($k = $open.Count - 1; $k -ge 0; $k--) { if ($open[$k].end -le $t) { $open.RemoveAt($k) } }
  $passes = if ($open.Count) { @($open | ForEach-Object text | Select-Object -Unique) } else { @('(none)') }
  foreach ($p in $passes) { if (-not $acc.ContainsKey($p)) { $acc[$p] = [Collections.Generic.List[double[]]]::new() }; $acc[$p].Add($row) }
}
function Get-Pct($p, $c, $q) {
  if ($c -lt 0 -or -not $acc.ContainsKey($p)) { return [double]::NaN }
  $l = [Collections.Generic.List[double]]::new($acc[$p].Count)
  foreach ($r in $acc[$p]) { if (-not [double]::IsNaN($r[$c])) { $l.Add($r[$c]) } }
  if ($l.Count -eq 0) { return [double]::NaN }
  $l.Sort(); return $l[[int][math]::Floor($q * ($l.Count - 1))]
}
function Format-Pct($v) { if ([double]::IsNaN($v)) { 'n/a' } else { '{0:F1}' -f $v } }

# Frames the capture held: the median of the passes' instance counts (most passes run once a frame).
$frames = @($count.Values | Sort-Object); $nFrames = [math]::Max(1, $frames[[int][math]::Floor(($frames.Count - 1) / 2)])
$total = ($time.Values | Measure-Object -Sum).Sum
"frames held (the median pass's instances): $nFrames"
''
'pass | share of labelled GPU time | ms a frame | instances | samples | SM issue p50 / p90 | warps in flight p50 / p90 (pixel / compute p50) | unallocated warps p50 | SMs active p50 | DRAM read / write p50'
'---|---:|---:|---:|---:|---:|---:|---:|---:|---:'
$passOrder = @($acc.Keys | Where-Object { $_ -ne '(none)' } | Sort-Object { - $time[$_] }) + @($time.Keys | Where-Object { -not $acc.ContainsKey($_) } | Sort-Object { - $time[$_] })
if ($acc.ContainsKey('(none)')) { $passOrder += '(none)' }
foreach ($p in $passOrder) {
  $n = if ($acc.ContainsKey($p)) { $acc[$p].Count } else { 0 }
  $share = if ($p -ne '(none)' -and $total) { '{0:P1}' -f ($time[$p] / $total) } else { '' }
  $perFrame = if ($p -ne '(none)') { '{0:F3}' -f ($time[$p] / 1e6 / $nFrames) } else { '' }
  '{0} | {1} | {2} | {3} | {4} | {5} / {6} | {7} / {8} ({9} / {10}) | {11} | {12} | {13} / {14}' -f $p, $share, $perFrame, $count[$p], $n,
    (Format-Pct (Get-Pct $p $col.issue 0.5)), (Format-Pct (Get-Pct $p $col.issue 0.9)),
    (Format-Pct (Get-Pct $p $warpCol 0.5)), (Format-Pct (Get-Pct $p $warpCol 0.9)),
    (Format-Pct (Get-Pct $p $col.pixel 0.5)), (Format-Pct (Get-Pct $p $col.compute 0.5)),
    (Format-Pct (Get-Pct $p $col.unal 0.5)), (Format-Pct (Get-Pct $p $col.active 0.5)),
    (Format-Pct (Get-Pct $p $col.dread 0.5)), (Format-Pct (Get-Pct $p $col.dwrite 0.5))
}

# The engine's own per-pass times from the same flight's frame records (the summary line, which
# holds percentiles rather than a frame's numbers, is skipped), to hold the labels' GPU times against.
$engine = @{}
$framesFile = Join-Path $Out 'frames.jsonl'
if (Test-Path $framesFile) {
  $fr = 0
  foreach ($l in [IO.File]::ReadLines($framesFile)) {
    $j = $l | ConvertFrom-Json -Depth 8
    if ($null -eq $j.PSObject.Properties['frame']) { continue }
    $g = if ($j.gpu_ms) { $j.gpu_ms } elseif ($j.reconstructed) { $j.reconstructed.gpu_ms }
    if (-not $g) { continue }; $fr++
    foreach ($pp in $g.PSObject.Properties) { if ($pp.Value -is [ValueType]) { $engine[$pp.Name] = $engine[$pp.Name] + [double]$pp.Value } }
  }
  foreach ($k in @($engine.Keys)) { $engine[$k] = $engine[$k] / [math]::Max(1, $fr) }
}
if ($engine.Count) {
  ''
  "The labels against the engine's own timer (ms a frame; the engine's mean over the flight's $fr records, the labels' over the $nFrames frames the capture held). A bucket is compared with the labels named as it or starting with its name; a bucket no label is named for is left blank, and the two are marked where they differ by more than a fifth:"
  'bucket | engine gpu_ms | labels | labels named | verdict'
  '---|---:|---:|---|---'
  foreach ($kv in ($engine.GetEnumerator() | Where-Object { $_.Value -gt 0.02 -and $_.Key -ne 'unbucketed' } | Sort-Object Value -Descending)) {
    $b = $kv.Key
    $match = @($time.Keys | Where-Object { $_ -ieq $b -or $_ -match ('^' + [regex]::Escape($b) + '[ _./:-]') })
    if ($match.Count -eq 0) { '{0} | {1:F3} | | | ' -f $b, $kv.Value; continue }
    $lab = (($match | ForEach-Object { $time[$_] }) | Measure-Object -Sum).Sum / 1e6 / $nFrames
    $verdict = if ($kv.Value -gt 0 -and [math]::Abs($lab - $kv.Value) / $kv.Value -gt 0.2) { 'DISAGREE: do not read its metrics' } else { 'agree' }
    '{0} | {1:F3} | {2:F3} | {3} | {4}' -f $b, $kv.Value, $lab, ($match -join ', '), $verdict
  }
}
