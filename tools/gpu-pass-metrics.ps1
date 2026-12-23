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
  The Vulkan trace and its registration: nsys installs its Vulkan layer by writing the layer's
  manifest into the registry before it starts the application, and on a machine where that has
  never been done an unelevated trace stops there, before engine-view starts ("Failed to register
  Vulkan extension JSON file(s). This operation requires registry writing permissions.",
  2026-11-30, 14:40). The owner ran one capture elevated that afternoon, at the owner's own offer; the
  registration stayed, and an unelevated capture with the trace has started since (the desert
  and the forest, the same day). Where the registration is missing `record` reports the refusal
  in nsys's own words and exits 4, and `-MetricsOnly` still records.
  The labels are `--trace=vulkan-annotations`: plain `--trace=vulkan` records the API calls and
  one GPU workload a submitted command buffer and no debug label, which is what the owner's
  elevated capture held (docs/experiments/frame-waits-on-the-card.md §8).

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
          --type jsonlines` (2026.1 and later; `-Stats` adds `nsys stats --report
          vulkan_gpu_marker_sum`, a second export to SQLite, off since T287), then joins every GPU metric sample to the pass labels whose GPU ranges hold it, and
          prints per pass: its share of the labelled GPU time, its milliseconds a frame, the
          median and 90th percentile of SM issue and of warps in flight (the three kinds summed,
          as a share of the SMs' warp slots; pixel and compute beside), unallocated warps where
          the metric set has them, SMs active, DRAM read and write, and the sampling instants
          that fell in it. An instant that falls in no label (between passes, or in another
          process's work) is counted as `(none)`. The export is read by a C# reader compiled once a
          process (T287: the PowerShell loop cost about 125 us a line, some 40 minutes for a forest
          capture's 2.1 GB); the last line says what the read cost by phase, and -ZonesJson keeps it
          as `reduction`.

  record -MetricsOnly and the label-free read (R219 stage 2, 2026-11-30). `--trace=none`: no
          Vulkan layer, so no registry write, and an unelevated agent can make it. The owner's
          settings are flown as given (no labels tunable); `nvidia-smi dmon -s pucvmt -o DT -d 1`
          is written beside as dmon.txt and the machine's state at both ends as state.txt; the
          wrapper refuses the launch (exit 6) unless, inside the lock, physical memory free is at
          least -MinFreeGb, the card under -MaxBusyPct busy on three looks and -MinCardFreeGb of
          it free. `read` on an export with no VULKAN_WORKLOAD table prints (a) every instant
          classed by the kinds of warp at least -KindThreshold % of the slots (pixel, compute,
          vtg, both, neither) with each class's share and the 10th/50th/90th percentiles of SM
          issue, warps in flight, SMs active and DRAM read and write; (b) the fold over the frame,
          anchored on the signal (a run of pixel instants at least -MinRunMs long is a frame's
          resolve), checked against the frame records' raster buckets and frame period, in 1 ms
          bins; (c) dmon's power over the window and over the flight's other busy seconds.
          -FromS/-ToS read part of the capture. Records before FrameGpu version 3 carry no start time for a
          pass or a frame, which is why the fold is anchored on the signal (docs/subsystems/bench.md);
          records of version 3 are also read by starts (below).

  read by starts (R285, 2026-11-30). Where the flight's frame records are FrameGpu version 3
          (`gpu_frame.first_ns`, the frame's first mark on the host's clock, and `gpu_frame.zones`,
          every timer zone with its start from that mark), `read` first deals every sampling
          instant to the zone that held it, labelled capture or metrics-only alike: the capture's
          session start is on the host's performance counter (`systemClockNs`), the clock the
          records' marks are on, so the two tie with no anchor. The tie is checked against the
          resolve's labels where the capture holds them, else against its runs of pixel warps, and
          the zones are shifted by what the check finds when it is past -TieToleranceMs; with no
          tie (no first mark, no session clock) one frame's layout is placed at each run of pixel
          warps. A zone wholly inside another (a resolve class's draw inside the resolve's) is
          the innermost's: its instants, and its milliseconds out of the holder's, so the holder's
          row reads only what no zone inside it holds (R408). Prints per zone its ms a frame,
          share of the frame, instants, SM issue, warps in
          flight by kind, SMs active and DRAM read and write; then every other rate the set
          samples for the zones of 0.2 ms or more; then, in a labelled capture, the two joins side
          by side where a label is named as a zone, both dealing an instant at the same point.
          -SampleAt start (the default) takes a timestamp as its sample period's start and deals
          the instant half a period after it; mid half a period before it; end at it. The default
          is the reading of the desert's labelled capture (frame-waits-on-the-card.md §9).
          The check's outcomes: tied (within -TieToleranceMs); anchored (past it, under -MaxSkewMs,
          the differences spread no wider than the tolerance: the zones shifted); refused, exit 3
          (past -MaxSkewMs, or spread wider: the one-counter premise failed); and "the tie is not
          checked" when fewer labels or runs fall within reach of a recorded resolve than half the
          recorded frames, every table then marked ON AN UNCHECKED TIE. A whole number of frames
          plus a small offset reads as the small offset and is not found. The tie is Windows only:
          there the records' clock (`time::monotonic_ns`, steady_clock, the performance counter) is
          the one `systemClockNs` is on; on Linux the two are not known to be one clock, and where
          the device has no calibrated timestamps `first_ns` is 0: both are read by the layout.
          The records carry zones only when engine-view ran with `--tunable renderer.frame.zones=true`,
          which `record` passes; a file without them says so and is read as before. Every form of
          the zones is read (R289): FrameGpu version 5's `gpu_frame.zones_ns` (a name index into
          the file's table, which every record's `added` builds in the records' order, the gap from
          the end of the zone before it to its start, `gap_ns`, and a length, in whole
          nanoseconds), version 4's (the same with the start whole, `start_ns`) and version 3's
          `gpu_frame.zones` (a name, `start_ms` and `ms` each), since the gate pairs a binary
          against a kept one of an older version. Where a record's times alone are read, the zones
          are cut from its line before it is parsed, so they cost that read next to nothing.

  gate    (T260; docs/ci/gate.md, "The card's occupancy by pass"). The gate's occupancy step: the
          budget file's `occupancy` flights (a budget run's scene and path at a size and settings of
          the flight's own), each `record`ed with the zones on and read by starts into
          `<Out>/<id>/read.txt` and `<id>/occupancy.json` (`read -ZonesJson`: the by-zone table as
          data), gathered in `<Out>/occupancy.json`. Metrics only: it exits 0 whatever a flight did
          and says in each entry's `state` what that was (recorded; not run, with its one line: nsys
          absent, nsys refusing for a permission, the machine not quiet, the card's lock not had
          within the flight's `lock_timeout_minutes` (30), no flight named; no frames;
          failed). Each flight's raw files are deleted in a `finally` on every way out, and named.
          Before the lock, a bounded wait for a quiet machine (T266): a look every `quiet.look_s` (30)
          for at most `quiet.wait_s` (300), kept in the entry as `quiet_wait`; never quiet is not run.
          A flight whose entry carries `limits` is judged by Test-OccupancyLimits (T262): the entry's
          `limits.state` and the step's `state`, red (over, the flight's own summary quiet: T276),
          inconclusive (over, the summary not quiet, without the field, or unread), green, none.
          -Previous <kept binaries> (T327; gate-occupancy.md, "An over judged by a pair"): a flight over its
          limits, and only one, is flown again as the budgets' pair flies (a warm-up of the kept binary,
          then kept, tip, tip, kept, each recorded and read alike, every side `--ddc <repo>/ddc`) and
          judged by Test-OccupancyPair at the budget file's pair floor: pass and paired make it green,
          pair-over red, and a pair that cannot settle it leaves the limit's state; the entry's `pair`
          says which, and the step's `pair_chains` the flights a pair completed.
  read -DropRaw deletes the raw files once read, whatever the read did (the coordinator's forest read).
  read takes GB20x's general set or its top-level set (`record -MetricSet gb20x-top`) from one table of
          their names (T267), names the set in its first line and in -ZonesJson, and prints the
          top-level set's memory columns by zone (the L1's and the L2's hits, the local-and-global
          traffic, the RT core, the pixel registers).
  read prints the top-level set's instruction traffic by zone where the export has it (T341): the
          requests the SMs' own instruction caches (the ICC) send on to the GCC, the mid-level cache
          that serves instructions, constants and descriptors between those caches and the L2, and
          the requests that miss the GCC too, each as a share of its instruction throughput and as
          GB/s; the GCC's constant hit rate; and a derived miss share, misses over requests summed over
          a zone's instants. The config's advice for a low instruction hit rate: less loop unrolling,
          no forced inlining, or callable shaders in ray tracing. NVIDIA's post (2024-08-08) reads
          misses rising faster than the work, with warps stalled on "no instruction", as hot code
          too large for the instruction cache (unrolling grows it, and warps drifting apart in
          their streams want more of it at once), and asks for less unrolling. The share is of the GCC's request traffic,
          not a hit rate of the SM's own cache, which the set does not sample. -ZonesJson adds the
          figures as a zone's `inst`; a capture without the names reads as before.
  record samples the card's watts beside the flight (T259; BoardPower.psm1) into power.csv, reduced
          over the frame records' measured windows into power.json and printed.
  ENGINE_NSYS names an nsys outside Program Files; ENGINE_BOARD_POWER_SMI an nvidia-smi (BoardPower.psm1's).

  The capture and the environment. A `.nsys-rep` and its export hold the environment nsys and
          engine-view were started with. `record` starts nsys from its wrapper with every variable
          whose name reads as a secret (KEY, TOKEN, SECRET, PASSWORD, PASSWD, CREDENTIAL, AUTH,
          COOKIE, any case) removed from that process alone; the rest of the environment is still
          in the capture. A capture is local: never shared, never committed.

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
    more than a fifth is marked, and its passes' metrics are not to be trusted. Seen here on
    2026-11-30: the resolve, the cull and the structure builds agree with the engine's timer;
    `trace` and `motion` read as nothing (0.001 ms against 1.79 and 0.73 on the forest), the
    bounce's passes the same, `deform` nearly double, and their samples fall in `(none)`.
    `-Serialize` does not change it.
  - The export's shape, read from 2026.6.1's own export on 2026-11-30 (a metrics-only capture):
    one JSON object a line, its table named by a "table" field. GPU_METRICS (timestamp, metricId,
    typeId, value; timestamps in ns from the session's start, every metric of a sample at one
    timestamp), TARGET_INFO_GPU_METRICS (metricId, metricName, typeId), StringIds (id, value). The
    labels' GPU ranges are VULKAN_WORKLOAD rows carrying a textId, which is what Nsight's own
    vulkan_gpu_marker_sum report sums, and what the annotated captures of 2026-11-30 held
    (start, end, eventClass, globalTid, correlationId, endCorrelationId, nameId, gpu, contextId,
    color, textId; a row with no textId is a submit's workload). Where a table is missing the
    reader prints every table it found with its columns and exits 3, naming what is missing.

.EXAMPLE
  # The desert's shake-down shape (2026-11-30): load about 14 s, 2.5 ms a frame offscreen at 4K.
  pwsh tools/gpu-pass-metrics.ps1 record -Exe <engine-view.exe> -Out <dir outside the tree> `
    -CameraPath <walk-path.json> -Delay 24 -Duration 40 -EngineArgs @('--scene', '<scene.json>', '--repeat', '10', ...)
  pwsh tools/gpu-pass-metrics.ps1 read -Out <dir>
#>
param(
  [Parameter(Position = 0, Mandatory)][ValidateSet('record', 'read', 'gate')][string]$Action,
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
  [switch]$MetricsOnly, # record: --trace=none, the counters alone (no labels); dmon and the machine's state beside
  [double]$MinFreeGb = 24, [double]$MinCardFreeGb = 22, [double]$MaxBusyPct = 15,   # record: the machine's state the flight starts only in
  [double]$KindThreshold = 2.0, # read: a kind of warp is in flight at an instant when its share of the slots is at least this (%)
  [double]$MinRunMs = 2.0, # read: the shortest run of pixel-warp instants taken as a frame's resolve in the fold
  [double]$FromS = 0, [double]$ToS = 0, # read: the part of the capture read (seconds from its first instant; 0 = its end); metrics only and the read by starts
  [ValidateSet('start', 'mid', 'end')][string]$SampleAt = 'start', # read by starts: where in its sample period an instant's timestamp stands (start: dealt half a period after it; mid: half a period before; end: at it)
  [double]$TieToleranceMs = 1.0, # read by starts: the clocks are taken as tied when the check finds them within this; past it the zones are shifted by what it found
  [double]$MaxSkewMs = 4.0, # read by starts: a check that finds the clocks further apart than this, or spread wider than -TieToleranceMs, refuses (exit 3): one counter is the premise
  [switch]$NoLock,
  [switch]$JsonlOnly,   # read: the export (profile.jsonl) is already made; no nsys command runs
  [string]$ZonesJson = '', # read: the by-zone table of the read by starts also written as JSON to this file (the gate's column, T260)
  [string]$Budget = '', [string]$Preset = 'msvc-release',   # gate: the budget file whose `occupancy` flights are flown, and the build whose engine-view flies them
  [switch]$Stats,   # read: also run `nsys stats --report vulkan_gpu_marker_sum` (a second, SQLite, export of the report; T287 made it opt-in)
  [switch]$DropRaw,   # read: delete the capture's raw files (report, export, database) once read, on every way out (T260)
  [int]$WarmFrames = 0,   # record: fly this many frames with no capture first, inside the same lock, so the driver has compiled every pipeline before the window opens (T260); the lease is then 20 minutes
  [int]$LockTimeoutMinutes = 240,   # record: how long the card's lock is waited for (gpu-lock.ps1 -TimeoutMinutes); a flight that never started under it exits 8. The gate's step waits 30 (T260's read)
  [string]$Previous = ''   # gate: the kept binary's folder (tools/after-gate.ps1 -CopyTo, its kept.json); a flight over its limits is flown again as a pair against it (T327)
)
$ErrorActionPreference = 'Stop'
# One text on every machine: `-f` formats by the thread's culture, and a table this tool prints is
# quoted on pages and matched by its test. Under pwsh in a Linux container the culture is the
# invariant one, where `{0:P1}` prints `55.6 %` and Windows' en-* prints `55.6%` (batch 81's gate:
# 15 checks red in three Linux legs, green on Windows). So the culture is pinned here, and a share
# is written `{0:F1}%` of a hundred times the fraction, never with the `P` format.
[cultureinfo]::CurrentCulture = [cultureinfo]::InvariantCulture

function Find-Nsys {
  if ($Nsys) { return $Nsys }
  # ENGINE_NSYS names an nsys outside Program Files (another install, or the gate's tests' stand-in);
  # one it names that is not there is the tool absent, never a search elsewhere.
  if ($env:ENGINE_NSYS) {
    if (-not (Test-Path -LiteralPath $env:ENGINE_NSYS)) { throw "nsys not found at ENGINE_NSYS ($env:ENGINE_NSYS)" }
    return $env:ENGINE_NSYS
  }
  $roots = @("$env:ProgramFiles\NVIDIA Corporation")
  $found = Get-ChildItem $roots -Directory -Filter 'Nsight Systems *' -ErrorAction SilentlyContinue |
    Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName 'target-windows-x64\nsys.exe' } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
  if (-not $found) { throw 'nsys.exe not found under Program Files\NVIDIA Corporation; pass -Nsys' }
  return $found
}

# **A capture stores the capturing process's whole environment** (2026-11-30): every `.nsys-rep`,
# and its export, holds every variable nsys and engine-view were started with, keys and tokens
# included. `record` starts nsys from a wrapper whose environment has every variable whose name
# reads as a secret removed (this function, names only: no value is read, printed or kept); the
# rest of the environment is still in the capture, which is local and never shared or committed.
function Select-ScrubbedNames {
  param([string[]]$Names)   # a param block, not inline: the wrapper is written from this body
  return @($Names | Where-Object { $_ -match '(?i)KEY|TOKEN|SECRET|PASSWORD|PASSWD|CREDENTIAL|AUTH|COOKIE' })
}

# **The last line of a file, read from its end in bounded time** (T267). `record` reads the flight's
# summary, the last line of `frames.jsonl`, and `Get-Content -Tail 1` took about 26 minutes over a
# walk's 18.9 MB of records of long lines (batch 82's second leg, 2026-12-02; the same call alone, some
# 43 minutes on another night's). This reads -Block bytes at a time backwards from the end until it has
# the line break before the last line (line breaks at the very end are not a line), so what it reads is
# the last line, the breaks after it and that one break, whatever the file holds before it. -MaxBytes
# bounds the line and the breaks after it together, exactly: the read never takes more than -MaxBytes
# and the one byte before them, and a file whose end holds more than that (a longer line, or a longer
# run of breaks) gives Line $null and says why. A leading U+FEFF (a byte-order mark) is dropped.
# Returns { Line; BytesRead; Why }. UTF-8.
function Read-LastLine {
  param([Parameter(Mandatory)][string]$Path, [int]$Block = 65536, [long]$MaxBytes = 16MB)
  $fs = [IO.FileStream]::new($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
  try {
    $pos = $fs.Length; $read = 0L; $cut = 0L; $text = $false; $start = -1; $limit = $MaxBytes + 1
    $chunks = [Collections.Generic.List[byte[]]]::new()
    $over = { if ($text) { "the last line and the breaks after it are longer than $MaxBytes bytes" } else { "the file ends in more than $MaxBytes bytes of line breaks" } }
    while ($pos -gt 0) {
      if ($read -ge $limit) { return [pscustomobject]@{ Line = $null; BytesRead = $read; Why = (& $over) } }
      $n = [int][math]::Min([math]::Min([long]$Block, $pos), $limit - $read); $pos -= $n
      $buf = [byte[]]::new($n); $fs.Position = $pos; $got = 0
      while ($got -lt $n) { $r = $fs.Read($buf, $got, $n - $got); if ($r -le 0) { throw "Read-LastLine: $Path ended early" }; $got += $r }
      $read += $n; $chunks.Insert(0, $buf)
      $i = $n - 1
      if (-not $text) { while ($i -ge 0 -and ($buf[$i] -eq 10 -or $buf[$i] -eq 13)) { $i--; $cut++ }; $text = $i -ge 0 }
      if ($text) { $nl = [Array]::LastIndexOf($buf, [byte]10, $i); if ($nl -ge 0) { $start = $nl + 1; break } }
    }
    # The whole file read with no break before the line: the line is the file's, and still bounded.
    if ($start -lt 0 -and $read -gt $MaxBytes) { return [pscustomobject]@{ Line = $null; BytesRead = $read; Why = (& $over) } }
    if (-not $text) { return [pscustomobject]@{ Line = ''; BytesRead = $read; Why = 'no line' } }
    if ($start -lt 0) { $start = 0 }   # the whole file is one line
    $total = 0L; foreach ($c in $chunks) { $total += $c.Length }
    $len = [int]($total - $start - $cut)
    $bytes = [byte[]]::new($len); $at = 0; $skip = $start
    foreach ($c in $chunks) {
      $from = [math]::Min($skip, $c.Length); $skip -= $from
      $take = [math]::Min($c.Length - $from, $len - $at); if ($take -gt 0) { [Array]::Copy($c, $from, $bytes, $at, $take); $at += $take }
    }
    $s = [Text.Encoding]::UTF8.GetString($bytes).TrimEnd("`r")
    if ($s.Length -and $s[0] -eq [char]0xFEFF) { $s = $s.Substring(1) }
    return [pscustomobject]@{ Line = $s; BytesRead = $read; Why = '' }
  } finally { $fs.Dispose() }
}

# The nvidia-smi every look reads: ENGINE_BOARD_POWER_SMI where it is set (BoardPower.psm1's
# stand-in, the tests'), else the one on PATH, else none, when the card is not looked at and the
# state says so (a machine with no NVIDIA tool has no nsys metrics either).
function Get-SmiCommand {
  if ($env:ENGINE_BOARD_POWER_SMI) { if (Test-Path -LiteralPath $env:ENGINE_BOARD_POWER_SMI) { return $env:ENGINE_BOARD_POWER_SMI } else { return '' } }
  if (Get-Command nvidia-smi -ErrorAction SilentlyContinue) { return 'nvidia-smi' }
  return ''
}

# One look at the machine, the three figures the flight's quiet check reads (T266): physical memory
# free (GB; NaN where it cannot be read: no CIM and no /proc/meminfo), the card's busy share (%) and its
# memory free (GB; NaN with no nvidia-smi). NaN is never busy, as the wrapper's check reads no card
# where there is no nvidia-smi.
function Get-QuietLook {
  param([string]$Smi)
  $free = [double]::NaN
  try {
    if ($IsWindows -or $env:OS -eq 'Windows_NT') { $free = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB }
    elseif (Test-Path -LiteralPath '/proc/meminfo') { $m = Select-String -LiteralPath '/proc/meminfo' -Pattern '^MemAvailable:\s+(\d+)'; if ($m) { $free = [double]$m.Matches[0].Groups[1].Value / 1MB } }
  } catch { $free = [double]::NaN }
  $busy = [double]::NaN; $card = [double]::NaN
  if ($Smi) {
    $l = @(& $Smi --query-gpu=utilization.gpu,memory.used,memory.total --format=csv,noheader,nounits) | Select-Object -First 1
    $p = "$l" -split ',\s*'
    if ($p.Count -ge 3) { $busy = [double]$p[0]; $card = ([double]$p[2] - [double]$p[1]) / 1024 }
  }
  [pscustomobject]@{ free_gb = $free; busy_pct = $busy; card_free_gb = $card }
}

# **A bounded wait for a quiet machine, outside the card's lease** (T266). The flight's own check looks
# once, inside the lock and after the warm-up, and refuses when the machine is not quiet: at six in the
# morning that held, and by day beside the owner's session it read `not run` at every gate, when a
# figure at each gate or every few was what was asked for. So before the lock is asked for, the step
# looks every -LookSeconds for at most -WaitSeconds until a look is quiet by the flight's own three
# figures, and says how long it waited and what each look saw; one never quiet is the flight's `not
# run`, and the lock is never asked for. -Look stands in for the machine (the tests).
function Wait-QuietCard {
  param([double]$MinFreeGb, [double]$MinCardFreeGb, [double]$MaxBusyPct, [double]$WaitSeconds = 300, [double]$LookSeconds = 30, [string]$Smi = '', [scriptblock]$Look = $null)
  $clock = [Diagnostics.Stopwatch]::StartNew()
  $seen = [Collections.Generic.List[object]]::new(); $quiet = $false; $k = 0
  $round = { param($v) if ([double]::IsNaN([double]$v)) { $null } else { [math]::Round([double]$v, 1) } }
  while ($true) {
    $at = $clock.Elapsed.TotalSeconds
    $l = if ($Look) { & $Look } else { Get-QuietLook -Smi $Smi }
    $ok = -not ([double]$l.free_gb -lt $MinFreeGb) -and -not ([double]$l.busy_pct -ge $MaxBusyPct) -and -not ([double]$l.card_free_gb -lt $MinCardFreeGb)
    $seen.Add([ordered]@{ at_s = [math]::Round($at, 1); free_gb = (& $round $l.free_gb); busy_pct = (& $round $l.busy_pct); card_free_gb = (& $round $l.card_free_gb); quiet = $ok })
    if ($ok) { $quiet = $true; break }
    # The looks keep their schedule, the k-th at k x -LookSeconds, so how many a wait takes is a
    # function of -WaitSeconds and -LookSeconds and never of how long a look took on a loaded machine
    # (a 1.3 s look once ended a 2 s wait after one look); a look that ran late is not slept after.
    $k++
    if ($k * $LookSeconds -gt $WaitSeconds) { break }
    $sleep = $k * $LookSeconds - $clock.Elapsed.TotalSeconds
    if ($sleep -gt 0) { Start-Sleep -Milliseconds ([int]($sleep * 1000)) }
  }
  [ordered]@{ quiet = $quiet; seconds = [math]::Round($clock.Elapsed.TotalSeconds, 1); looks = $seen.Count; wait_s = $WaitSeconds; look_s = $LookSeconds
              needs = "physical memory free at least $MinFreeGb GB, the card under $MaxBusyPct % busy and at least $MinCardFreeGb GB of it free"; seen = $seen.ToArray() }
}

# Whether a flight flew on a quiet machine (T276): the flight's own summary, the last line of its frame
# records, read as the budgets read theirs (tools/lib/FrameBudget.psm1's Test-FrameBudgetRun: the
# harness's `quiet`, which weighs others' CPU and the card's use at both ends of the flight and
# another's lock; bench.md, "Measuring on a shared machine"), and said as they say it
# (Format-MachineState). Only `quiet` true is quiet: false, the field absent, or a summary that cannot
# be read is not known quiet, so a pass over its limit beside it is inconclusive, never red on a
# guess. The wrapper's CPU stamps in `state.txt` stay recorded figures and decide nothing.
function Get-FlightQuiet {
  param([string]$FramesFile)
  $line = $null
  if ($FramesFile -and (Test-Path -LiteralPath $FramesFile)) { try { $line = (Read-LastLine -Path $FramesFile).Line } catch { $line = $null } }
  if (-not $line) { return [pscustomobject]@{ quiet = $false; why = "the flight's summary could not be read (no last line of its frame records)" } }
  $s = try { $line | ConvertFrom-Json } catch { $null }
  if ($null -eq $s) { return [pscustomobject]@{ quiet = $false; why = "the flight's summary could not be read (its last line is not JSON)" } }
  if (-not $s.PSObject.Properties['quiet'] -or $null -eq $s.quiet) { return [pscustomobject]@{ quiet = $false; why = "the flight's summary records no quiet field" } }
  [pscustomobject]@{ quiet = [bool]($s.PSObject.Properties['quiet'] -and $s.quiet); why = "the flight's summary: $(Format-MachineState $s)" }
}

# **A limit per pass and statistic** (T262; docs/ci/gate-occupancy.md, "The limit per pass"). The budget file's
# occupancy flight carries `limits`: the frame's milliseconds at most (`frame_ms`), and per zone its
# milliseconds at most (`ms`) and its SM issue and warps in flight at least (`issue`, `warps`, the
# median's share, %), each outside the floor seven flights of one scene gave. A zone or the frame past
# its milliseconds, or a share under its limit in a zone past its milliseconds, is `over`; a share under
# its limit at milliseconds within theirs is a fall at the same milliseconds, named as a fall in watts is
# and holding nothing. Over is `red` only when -Quiet says the flight's own summary called the machine
# quiet (Get-FlightQuiet, T276), and `inconclusive` otherwise, the default; nothing over is `green`; a
# zone the limits name and the table lacks is named under `missing`; no table dealt, or no limits, is
# `none`. Culture-free: the invariant culture is the tool's.
function Test-OccupancyLimits {
  param($Occupancy, $Limits, [bool]$Quiet = $false, [string]$QuietWhy = '')
  $r = [ordered]@{ state = 'none'; why = ''; over = @(); falls = @(); missing = @(); quiet = $Quiet; quiet_why = $QuietWhy }
  $has = { param($o, $n) $null -ne $o -and $o.PSObject.Properties[$n] -and $null -ne $o.$n }
  if (-not $Limits) { $r.why = 'the flight names no limits'; return $r }
  if (-not $Occupancy -or "$($Occupancy.state)" -ne 'dealt') { $r.why = 'nothing was dealt to judge'; return $r }
  $over = [Collections.Generic.List[string]]::new(); $falls = [Collections.Generic.List[string]]::new(); $missing = [Collections.Generic.List[string]]::new()
  if ((& $has $Limits 'frame_ms') -and (& $has $Occupancy 'frame_ms') -and [double]$Occupancy.frame_ms -gt [double]$Limits.frame_ms) {
    $over.Add(('the frame {0:F3} ms over its {1:F3}' -f [double]$Occupancy.frame_ms, [double]$Limits.frame_ms))
  }
  if (& $has $Limits 'zones') {
    foreach ($p in $Limits.zones.PSObject.Properties) {
      $lim = $p.Value; $z = @($Occupancy.zones | Where-Object { $_.zone -eq $p.Name }) | Select-Object -First 1
      if (-not $z -or $null -eq $z.ms) { $missing.Add($p.Name); continue }
      $msOver = (& $has $lim 'ms') -and [double]$z.ms -gt [double]$lim.ms
      if ($msOver) { $over.Add(('{0} {1:F3} ms over its {2:F3}' -f $p.Name, [double]$z.ms, [double]$lim.ms)) }
      foreach ($s in 'issue', 'warps') {
        if (-not (& $has $lim $s) -or -not (& $has $z $s) -or -not (& $has $z.$s 'p50')) { continue }
        if ([double]$z.$s.p50 -lt [double]$lim.$s) {
          $t = '{0} {1} {2:F0}% under its {3:F0}%' -f $p.Name, $(if ($s -eq 'issue') { 'SM issue' } else { 'warps in flight' }), [double]$z.$s.p50, [double]$lim.$s
          if ($msOver) { $over.Add($t) } else { $falls.Add($t + ' at the same milliseconds') }
        }
      }
    }
  }
  $r.over = $over.ToArray(); $r.falls = $falls.ToArray(); $r.missing = $missing.ToArray()
  if ($over.Count) {
    $r.state = if ($Quiet) { 'red' } else { 'inconclusive' }
    $r.why = if ($Quiet) { "over on a quiet machine ($QuietWhy): $($over -join '; ')" } else { "over on a machine not known quiet ($QuietWhy): $($over -join '; ')" }
  } else { $r.state = 'green'; $r.why = 'every pass within its limits' + $(if ($falls.Count) { "; named: $($falls -join '; ')" } else { '' }) }
  if ($missing.Count) { $r.why += "; the table has no zone $($missing -join ', ') the limits name" }
  return $r
}

# **The lines a pair reads** (T327; docs/ci/gate-occupancy.md, "An over judged by a pair"): one flight's table
# against the limits, a line a statistic the limits hold (the frame's milliseconds, each zone's
# milliseconds, SM issue and warps in flight), with its value, its limit and whether it is over by
# Test-OccupancyLimits' own rule: milliseconds past theirs, a share under its limit only in a zone past
# its milliseconds. A zone the table lacks gives no line.
function Get-OccupancyLines {
  param($Occupancy, $Limits)
  $has = { param($o, $n) $null -ne $o -and $o.PSObject.Properties[$n] -and $null -ne $o.$n }
  $lines = [Collections.Generic.List[object]]::new()
  if (-not $Limits -or -not $Occupancy) { return $lines.ToArray() }
  if ((& $has $Limits 'frame_ms') -and (& $has $Occupancy 'frame_ms')) {
    $lines.Add([pscustomobject]@{ Line = 'the frame'; Stat = 'ms'; Value = [double]$Occupancy.frame_ms; Limit = [double]$Limits.frame_ms; Over = [double]$Occupancy.frame_ms -gt [double]$Limits.frame_ms })
  }
  if (& $has $Limits 'zones') {
    foreach ($p in $Limits.zones.PSObject.Properties) {
      $lim = $p.Value; $z = @($Occupancy.zones | Where-Object { $_.zone -eq $p.Name }) | Select-Object -First 1
      if (-not $z -or $null -eq $z.ms) { continue }
      $msOver = (& $has $lim 'ms') -and [double]$z.ms -gt [double]$lim.ms
      if (& $has $lim 'ms') { $lines.Add([pscustomobject]@{ Line = $p.Name; Stat = 'ms'; Value = [double]$z.ms; Limit = [double]$lim.ms; Over = $msOver }) }
      foreach ($s in 'issue', 'warps') {
        if (-not (& $has $lim $s) -or -not (& $has $z $s) -or -not (& $has $z.$s 'p50')) { continue }
        $lines.Add([pscustomobject]@{ Line = $p.Name; Stat = $s; Value = [double]$z.$s.p50; Limit = [double]$lim.$s; Over = $msOver -and [double]$z.$s.p50 -lt [double]$lim.$s })
      }
    }
  }
  return $lines.ToArray()
}

<#
  **An over judged by a pair** (T327; docs/ci/gate-occupancy.md, "An over judged by a pair"). The budgets' pair
  (ADR-0085; tools/lib/FrameBudget.psm1's Test-FrameBudgetPair) over the occupancy's lines: -Kept and
  -Tip are the two kept-binary flights' and the two tip flights' tables in flight order (kept 1,
  kept 2; tip 1, tip 2; $null for a flight that recorded none), -Sessions the four flights' session
  states (Get-SessionState: previous-1, tip-1, tip-2, previous-2), -Floor the budget file's
  `tolerance.pair.gpu.median`. Each flight's number is an upper bound, so a line under its limit in
  either tip flight is under it, and a pair with no line over in both tip flights is `pass` (a line one
  tip flight lacks is read as over there, as the budgets read one, and is `unpaired`). Each line
  over in both is Get-PairLineState's: milliseconds at the floor, a share at none (the budget file
  holds no floor for a share, so it is `unpaired`, its difference said). Any line dearer is
  `pair-over`; else any unsteady or unpaired is `busy` (the pair cannot settle it); else `paired`,
  unless the kept binary's chain for this flight has reached -ChainMost (`tolerance.pair.chain_most`;
  0, the file holding none, ends every chain, as the budgets' does), when it is `busy` and says the
  chain's end. A pair that cannot be read (a flight with no table, the
  flights in different session states) is `busy` and says why.
#>
function Test-OccupancyPair {
  param($Limits, [object[]]$Kept, [object[]]$Tip, $Floor, [int]$Chain = 0, [int]$ChainMost = 0, [string[]]$Sessions = @())
  $r = [ordered]@{ verdict = 'busy'; why = ''; rows = @(); chain = $Chain }
  $names = @('previous-1', 'previous-2'); $gone = @()
  for ($i = 0; $i -lt 2; $i++) { if ($null -eq @($Kept)[$i]) { $gone += $names[$i] } }
  for ($i = 0; $i -lt 2; $i++) { if ($null -eq @($Tip)[$i]) { $gone += "tip-$($i + 1)" } }
  if ($gone) { $r.why = "the pair is not read: $($gone -join ', ') recorded no table"; return $r }
  $seen = @($Sessions | Where-Object { $_ } | Select-Object -Unique)
  if ($Sessions.Count -and ($seen.Count -ne 1 -or $seen[0] -in 'changed', 'unknown')) {
    $r.why = "the pair is not read: its flights' session states are $($Sessions -join ', '), not one known state"; return $r
  }
  $t1 = @(Get-OccupancyLines -Occupancy $Tip[0] -Limits $Limits); $t2 = @(Get-OccupancyLines -Occupancy $Tip[1] -Limits $Limits)
  $k1 = @(Get-OccupancyLines -Occupancy $Kept[0] -Limits $Limits); $k2 = @(Get-OccupancyLines -Occupancy $Kept[1] -Limits $Limits)
  $at = { param($set, $row) @($set | Where-Object { $_.Line -eq $row.Line -and $_.Stat -eq $row.Stat }) | Select-Object -First 1 }
  $rows = @()
  # Every line either tip flight holds: a line under its limit in one tip flight is under it, and a
  # line one tip flight lacks is read as over there, as the budgets' Test-FrameBudgetPair reads a line
  # its second flight lacks, so its row has one tip number and is `unpaired` (the pair cannot settle it).
  $keys = @(@($t1) + @($t2) | ForEach-Object { "$($_.Line)|$($_.Stat)" } | Select-Object -Unique)
  foreach ($key in $keys) {
    $a = @($t1 | Where-Object { "$($_.Line)|$($_.Stat)" -eq $key }) | Select-Object -First 1
    $b = @($t2 | Where-Object { "$($_.Line)|$($_.Stat)" -eq $key }) | Select-Object -First 1
    if (($a -and -not $a.Over) -or ($b -and -not $b.Over)) { continue }
    $row = if ($a) { $a } else { $b }
    $tipv = @(@($a, $b) | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_.Value })
    $kv = @(@((& $at $k1 $row), (& $at $k2 $row)) | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_.Value })
    $st = Get-PairLineState -Previous $kv -Tip $tipv -Floor $(if ($row.Stat -eq 'ms') { $Floor } else { $null })
    $rows += [pscustomobject]@{ Line = $row.Line; Stat = $row.Stat; Limit = $row.Limit; Previous = $kv; Tip = $tipv; Difference = $st.Difference; Floor = $st.Floor; State = $st.State }
  }
  $r.rows = $rows
  if (-not $rows) { $r.verdict = 'pass'; $r.why = 'each line under its limit in a tip flight of the pair'; return $r }
  $states = @($rows | ForEach-Object { $_.State })
  if ($states -contains 'dearer') { $r.verdict = 'pair-over'; $r.why = 'a steady pair says the tip costs more than the kept binary by more than the floor'; return $r }
  if ($states | Where-Object { $_ -ne 'within' }) { $r.verdict = 'busy'; $r.why = "the pair cannot settle it: $(@($rows | Where-Object { $_.State -ne 'within' } | ForEach-Object { "$($_.Line) $($_.Stat) $($_.State)" }) -join ', ')"; return $r }
  # As the budgets' (Test-FrameBudgetPair): a chain at or past chain_most, and with no chain_most (0) any chain, pairs nothing.
  if ($Chain -ge $ChainMost) { $r.verdict = 'busy'; $r.why = "the kept binary's flight rests on $Chain pairs in a row, the chain's end (tolerance.pair.chain_most $ChainMost): it needs a flight within its limits by itself"; return $r }
  $r.verdict = 'paired'; $r.why = 'over only beside the kept binary flown in the same minutes, and within the floor of it'
  return $r
}

# The column's state after a pair (T327): **a quiet over stays red whatever the pair says**
# (ADR-0085 decision 2 holds the budgets' quiet over so, and whether the occupancy may differ is the
# owner's choice, not made: docs/ci/gate-occupancy.md, "What the owner decides about the pair", point 1), so the
# pair over a red flight is evidence and decides nothing. Over a busy flight's inconclusive a pair that
# settles decides (`pass` and `paired` green, `pair-over` red) and one that cannot (`busy`) leaves it.
function Resolve-OccupancyPairState([string]$Before, [string]$Verdict) {
  if ($Before -eq 'red') { return 'red' }
  switch ($Verdict) { 'pass' { return 'green' } 'paired' { return 'green' } 'pair-over' { return 'red' } default { return $Before } }
}

# What the column's line adds when a pair read `pass` or `paired` over a quiet over (T327): the column
# is red because the over was quiet, not by the pair, and the merge is the owner's. '' otherwise.
function Get-OccupancyPairHeld([string]$Before, [string]$Verdict) {
  if ($Before -ne 'red' -or $Verdict -notin 'pass', 'paired') { return '' }
  return "the column stays red: the over was on a quiet machine, which a pair does not turn green (ADR-0085 decision 2; the owner has not chosen otherwise for the occupancy), so the pair's $Verdict is evidence and the merge is the owner's"
}

# The step's state and chains over its flights (T327): red if any flight is red, else inconclusive,
# else green, none when no flight was judged; a paired flight is judged by what the pair left
# (Resolve-OccupancyPairState). A chain entry is written only for a flight whose column the pair
# turned green (`paired`, as the budgets' T253: one more than the kept binary's chain for it), so a
# quiet red never lengthens a chain, and a flight within its limits by itself is not named.
function Get-OccupancyStepVerdict($Entries) {
  $judged = @(@($Entries) | ForEach-Object { if ($_.Contains('pair') -and $_.pair) { $_.pair.state } elseif ($_.Contains('limits') -and $_.limits) { $_.limits.state } })
  $state = if ($judged -contains 'red') { 'red' } elseif ($judged -contains 'inconclusive') { 'inconclusive' } elseif ($judged -contains 'green') { 'green' } else { 'none' }
  $chains = [ordered]@{}
  foreach ($e in @($Entries)) {
    if ($e.Contains('pair') -and $e.pair -and $e.pair.verdict -eq 'paired' -and $e.pair.state -eq 'green') { $chains[$e.id] = [int]$e.pair.chain + 1 }
  }
  return [ordered]@{ state = $state; pair_chains = $chains }
}

<#
  The pair's flights (T327), as the budgets' pair flies them (Get-PairFlights): one unjudged warm-up
  flight of the kept binary, then kept, tip, tip, kept, each a `record` of its own under its own lock
  with the gate flight's settings, warm-up frames and capture window, and each but the warm-up `read`
  by starts: the profiler on every side, so its cost is in both and never one side's. Every side is
  given the tree's derived-data root (`--ddc <repo>/ddc`), since a binary copied out of its checkout
  finds none and decodes its textures (bench.md, "Frame budgets": the erg's pairing that lied); the bounded wait for a quiet
  machine comes before each. Each flight's folder is `<Dir>/pair/<side>-<n>` and its raw files are
  deleted in a `finally`, as the gate flight's are. -KeptDir is read as the budgets read it
  (Read-KeptBinary: its kept.json, its budgets decided green, its engine-view the bytes it
  names), and then by its occupancy column (T328: refused when the kept gate held it red, or
  when the record keeps none); one that is no reference flies nothing and leaves the limit's
  state. The kept binary's chain for this
  flight is its kept.json's `budgets.pair_chains["occupancy:<id>"]` (tools/gate.ps1 writes it there,
  so tools/after-gate.ps1 keeps it with no change of its own).
#>
function Invoke-OccupancyPair {
  param([string]$Id, [string]$Dir, [hashtable]$Rec, [hashtable]$Wait, $Limits, $Plan, [string]$Repo, [string]$Before, [string]$KeptDir)
  $p = [ordered]@{ against = ''; kept_sha256 = ''; verdict = 'busy'; why = ''; chain = 0; rows = @(); flights = @(); state_before = $Before; state = $Before }
  $k = Read-KeptBinary -Dir $KeptDir
  if (-not $k.Ok) { $p.why = "not paired: $($k.Why)"; return $p }
  # A binary merged by hand past an occupancy red is no reference for this pair (T328); the budgets'
  # pair reads it as before.
  if (-not $k.OccupancyOk) { $p.why = "not paired: $($k.OccupancyWhy)"; return $p }
  $p.against = $k.Said; $p.kept_sha256 = $k.Sha256
  $key = "occupancy:$Id"
  $p.chain = if ($k.PairChains.ContainsKey($key)) { [int]$k.PairChains[$key] } else { 0 }
  $tables = @{}; $sessions = @{}; $flown = [Collections.Generic.List[object]]::new()
  foreach ($fl in (Get-PairFlights)) {
    $name = "$($fl.Side)-$($fl.N)"
    $sub = Join-Path $Dir "pair/$name"
    $one = [ordered]@{ flight = $name; binary = $(if ($fl.Exe -eq 'previous') { 'kept' } else { 'tip' }); state = 'failed'; why = ''; session = ''; quiet_wait = $null; raw_deleted = @(); raw_bytes = 0 }
    try {
      New-Item -ItemType Directory -Force $sub | Out-Null
      $one.quiet_wait = Wait-QuietCard @Wait
      if (-not $one.quiet_wait.quiet) { $one.state = 'not run'; $one.why = "the machine was not quiet within $($one.quiet_wait.wait_s) s; the lock was not asked for"; continue }
      $r = @{} + $Rec
      $r.Out = $sub; $r.Exe = $(if ($fl.Exe -eq 'previous') { $k.Exe } else { $Rec.Exe })
      $r.EngineArgs = @($Rec.EngineArgs) + @('--ddc', (Join-Path $Repo 'ddc'))
      $said = @(& $PSCommandPath record @r *>&1 | ForEach-Object { "$_" })
      $code = $LASTEXITCODE
      $said | Where-Object { $_ -notmatch '^\s*(\[\d+/\d+\]\s*)?\[=*\s*\d+%' } | Set-Content -LiteralPath (Join-Path $sub 'record.txt')
      if ($code) { $one.why = "record exited $code"; continue }
      $last = (Read-LastLine -Path (Join-Path $sub 'frames.jsonl')).Line
      $sum = if ($last) { try { $last | ConvertFrom-Json } catch { $null } } else { $null }
      $one.session = if ($sum) { Get-SessionState -Summary $sum } else { 'unknown' }
      if (-not $fl.Judged) { $one.state = 'warm-up'; continue }
      $zj = Join-Path $sub 'occupancy.json'
      $read = @(& $PSCommandPath read -Out $sub -ZonesJson $zj *>&1 | ForEach-Object { "$_" } | Where-Object { $_ -notmatch '^\s*(\[\d+/\d+\]\s*)?\[=*\s*\d+%' })
      $code = $LASTEXITCODE
      $read | Set-Content -LiteralPath (Join-Path $sub 'read.txt')
      if (-not (Test-Path -LiteralPath $zj)) { $one.why = "read exited $code and wrote no table"; continue }
      $t = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
      if ("$($t.state)" -ne 'dealt') { $one.state = 'no frames'; $one.why = "$($t.why)"; continue }
      $one.state = 'recorded'; $tables[$name] = $t; $sessions[$name] = $one.session
    } catch {
      $one.state = 'failed'; $one.why = "$($_.Exception.Message)"
    } finally {
      $gone = @(Remove-CaptureRaw -Dir $sub)
      $one.raw_deleted = @($gone | ForEach-Object { $_.Name }); $one.raw_bytes = [long](($gone | Measure-Object Bytes -Sum).Sum)
      $flown.Add($one)
    }
  }
  $p.flights = $flown.ToArray()
  $pairTol = $Plan.tolerance.PSObject.Properties['pair']
  $most = if ($null -ne $pairTol -and $null -ne $pairTol.Value -and $null -ne $pairTol.Value.PSObject.Properties['chain_most']) { [int]$pairTol.Value.chain_most } else { 0 }
  $order = @('previous-1', 'tip-1', 'tip-2', 'previous-2')
  $j = Test-OccupancyPair -Limits $Limits -Kept @($tables['previous-1'], $tables['previous-2']) -Tip @($tables['tip-1'], $tables['tip-2']) `
    -Floor (Get-PairFloor $Plan 'gpu' 'median') -Chain $p.chain -ChainMost $most -Sessions @($order | ForEach-Object { if ($sessions.ContainsKey($_)) { $sessions[$_] } else { 'unknown' } })
  $p.verdict = $j.verdict; $p.why = $j.why; $p.rows = $j.rows
  $p.state = Resolve-OccupancyPairState -Before $Before -Verdict $j.verdict
  $held = Get-OccupancyPairHeld -Before $Before -Verdict $j.verdict
  if ($held) { $p.why = "$($p.why); $held" }
  return $p
}

# One line of a pair as the console and the verdict's reader print it. Culture-free.
function Format-OccupancyPairRow($Row) {
  $n = { param($v) if ($null -eq $v) { 'n/a' } else { '{0:F3}' -f [double]$v } }
  '{0} {1}: previous {2}; tip {3}; tip - previous {4}, floor {5}: {6}' -f $Row.Line, $Row.Stat, ((@($Row.Previous) | ForEach-Object { & $n $_ }) -join ', '),
    ((@($Row.Tip) | ForEach-Object { & $n $_ }) -join ', '), (& $n $Row.Difference), (& $n $Row.Floor), $Row.State
}

if ($Action -eq 'record') {
  if (-not $Exe -or -not (Test-Path $Exe)) { throw "-Exe: engine-view.exe not found ($Exe)" }
  if (-not $CameraPath -or -not (Test-Path $CameraPath)) { throw "-CameraPath not found ($CameraPath)" }
  $nsys = Find-Nsys
  $Exe = (Resolve-Path $Exe).Path; $CameraPath = (Resolve-Path $CameraPath).Path
  New-Item -ItemType Directory -Force $Out | Out-Null
  $Out = (Resolve-Path $Out).Path
  $view = @($EngineArgs) + @('--offscreen', '--audio', 'off', '--camera-path', $CameraPath,
    '--benchmark', "$Out\frames.jsonl", '--report', "$Out\report.json")
  # The labels only where the Vulkan trace can see them: a metrics-only flight is the owner's settings as written.
  if (-not $MetricsOnly) { $view += @('--tunable', 'renderer.graph.labels=true') }
  if ($Serialize) { $view += @('--tunable', 'renderer.graph.serialize=true') }
  # The zones' starts in the records (R285): off by default, since every other record has no use
  # for them; the read by starts needs them.
  $view += @('--tunable', 'renderer.frame.zones=true')
  # --kill=false: nsys never ends engine-view. The flight is sized to end by itself after
  # -Delay + -Duration (the path, --warmup and --repeat), and the wrapper waits for it.
  # -MetricsOnly (R219 stage 2): no Vulkan trace, so no layer and no registry write, which is what
  # an unelevated capture on this machine can make; the reader splits its samples by warp kind.
  # vulkan-annotations, not vulkan: the plain trace records the API calls and one GPU workload a
  # submitted command buffer and no debug label (its report says COLLECT_DEBUG_MARKERS = false,
  # the owner's elevated capture of 2026-11-30), and the labels are the whole of the join.
  $trace = if ($MetricsOnly) { @('--trace=none') } else { @('--trace=vulkan-annotations', '--vulkan-gpu-workload=individual') }
  $prof = @('profile') + $trace + @('--sample=none', '--cpuctxsw=none',
    '--gpu-metrics-devices=0', "--gpu-metrics-frequency=$Frequency", "--delay=$Delay", "--duration=$Duration",
    '--kill=false', '--force-overwrite=true', '-o', "$Out\profile")
  if ($MetricSet) { $prof += "--gpu-metrics-set=$MetricSet" }
  $all = $prof + @($Exe) + $view
  $all | Set-Content "$Out\arguments.txt"
  & $nsys --version | Set-Content "$Out\nsys-version.txt"
  $smiCmd = Get-SmiCommand
  if ($smiCmd) { & $smiCmd --query-gpu=name,driver_version,clocks.max.sm,power.limit --format=csv | Set-Content "$Out\gpu.txt" }
  else { 'no nvidia-smi' | Set-Content "$Out\gpu.txt" }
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
    # The machine's state at each end (the counters are device-wide: a capture beside another
    # program's work is not this flight's), and the card's own once-a-second figures across the
    # flight for the watts (dmon ends by itself after its count; nothing is stopped by force).
    ('$smi = ' + (& $lit $smiCmd))
    'function Get-State { $os = Get-CimInstance Win32_OperatingSystem; $cpu = (Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average'
    '  $g = if ($smi) { (& $smi --query-gpu=utilization.gpu,memory.used,memory.total,power.draw --format=csv,noheader) -join '' '' } else { ''no nvidia-smi'' }'
    '  ''{0:o} free_physical_gb={1:F1} cpu_pct={2} gpu={3}'' -f (Get-Date), ($os.FreePhysicalMemory / 1MB), $cpu, $g }'
    '$state = Join-Path $out ''state.txt''; ''start '' + (Get-State) | Set-Content $state'
    # -WarmFrames: the same flight for a few frames with no capture, inside this lock and before the
    # quiet check, so the driver has compiled every pipeline before nsys's fixed window opens (a binary
    # whose resolve changed compiles its largest pipeline cold for minutes: five and a half on the
    # forest's, 2026-11-30; a window placed by -Delay would hold the compile and no frame).
    ('$warm = @(' + ((@($EngineArgs) + @('--offscreen', '--audio', 'off', '--frames', "$WarmFrames") | ForEach-Object { & $lit $_ }) -join ', ') + ')')
    $(if ($WarmFrames -gt 0) { 'if ($warm -notcontains ''--offscreen'') { Write-Error ''refused: the warm-up is not --offscreen''; exit 2 }; $w0 = Get-Date; & $exe @warm *> (Join-Path $out ''warm.log''); $wc = $LASTEXITCODE; (''warm-up exit {0} in {1:F1} s'' -f $wc, ((Get-Date) - $w0).TotalSeconds) | Add-Content $state; if ($wc) { exit 7 }' } else { '' })
    # The machine is looked at here, inside the lock and just before the launch, because the queue
    # can be minutes long and another session's flight can end just before ours (2026-11-30).
    ('$minFree = ' + $MinFreeGb + '; $minCard = ' + $MinCardFreeGb + '; $maxBusy = ' + $MaxBusyPct)
    '$ok = ((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB) -ge $minFree'
    'for ($i = 0; $smi -and $i -lt 3; $i++) { $l = (& $smi --query-gpu=utilization.gpu,memory.used,memory.total --format=csv,noheader,nounits) -split '',\s*'''
    '  if ([double]$l[0] -ge $maxBusy -or ([double]$l[2] - [double]$l[1]) / 1024 -lt $minCard) { $ok = $false }; Start-Sleep -Seconds 1 }'
    'if (-not $ok) { "refused: the machine is not quiet enough (physical memory free under $minFree GB, the card $maxBusy % busy or more, or under $minCard GB of it free)" | Add-Content $state; exit 6 }'
    # dmon from the real nvidia-smi only: Start-Process on a stand-in's .ps1 would open it, not run it.
    $(if ($MetricsOnly -and $smiCmd -eq 'nvidia-smi') { ('$dmon = Start-Process nvidia-smi -ArgumentList ''dmon -s pucvmt -o DT -d 1 -c ' + ($Delay + $Duration + 90) + ''' -NoNewWindow -PassThru -RedirectStandardOutput (Join-Path $out ''dmon.txt'')') } else { '$dmon = $null' })
    # The wrapper is its own process: what it removes is gone from nsys's and engine-view's
    # environment only, never from the caller's. Names only, counted; no value is read.
    ('function Select-ScrubbedNames {' + ${function:Select-ScrubbedNames}.ToString() + '}')
    '$scrubbed = Select-ScrubbedNames @((Get-ChildItem Env:).Name); foreach ($n in $scrubbed) { Remove-Item -LiteralPath "Env:$n" }'
    '''scrubbed '' + $scrubbed.Count + '' variables whose names read as secrets from the capture''''s environment'' | Add-Content $state'
    '$t0 = Get-Date'
    '''launch '' + $t0.ToString(''o'') | Add-Content $state'
    '& $nsys @argv 1> (Join-Path $out ''stdout.log'') 2> (Join-Path $out ''stderr.log'')'
    '$code = $LASTEXITCODE'
    'Get-Process engine-view -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe -and $_.StartTime -ge $t0 } | Wait-Process'
    '''end '' + (Get-State) | Add-Content $state'
    'if ($dmon) { $dmon | Wait-Process }'
    'exit $code'
  ) | Set-Content $wrapper
  $exec = 'pwsh -NoProfile -File ' + $(if ($wrapper -match '\s') { & $lit $wrapper } else { $wrapper })
  # The card's watts beside the flight (T259; bench.md, "The card's watts beside a flight"): the
  # sampler BoardPower.psm1 gives flythrough.ps1 and frame-budget.ps1, started before the lock and
  # stopped in a `finally` on every way out, kept as power.csv and reduced over the frame records'
  # `measured` windows only, so the lock's wait and the load are not in it.
  Import-Module (Join-Path $PSScriptRoot 'lib/BoardPower.psm1') -Force
  $sampler = Start-BoardPowerSampler -Path (Join-Path $Out 'power.csv')
  try {
    if ($NoLock) { pwsh -NoProfile -File $wrapper }
    else {
      $lock = Join-Path $PSScriptRoot 'gpu-lock.ps1'
      # A warm-up may compile the resolve cold: one declared 20-minute lease (AGENTS.md's lock rule).
      $minutes = if ($WarmFrames -gt 0) { 20 } else { [math]::Ceiling(($Delay + $Duration) / 60) + 8 }
      pwsh -NoProfile -File $lock run -Minutes $minutes -TimeoutMinutes $LockTimeoutMinutes `
        -Purpose "the per-pass GPU metrics under Nsight (R219, T260)$(if ($WarmFrames -gt 0) { ', after a warm-up: 20 minutes declared for a cold compile' })" -Exec $exec
    }
    $code = $LASTEXITCODE
  } finally { Stop-BoardPowerSampler $sampler }
  # What record does after the flight, timed (T287): the 46 minutes of CPU seen after a standing
  # flight in batch 83 were `Get-Content -Tail 1` here, which T267 had replaced the night before in a
  # tree that flight did not have. Kept in state.txt so the next one is a number, not a sighting.
  $reduce = [Diagnostics.Stopwatch]::StartNew()
  # From the file's end, never `Get-Content -Tail` (T267: 26 minutes over a walk's records).
  $summaryLine = if (Test-Path "$Out\frames.jsonl") { (Read-LastLine -Path "$Out\frames.jsonl").Line } else { '' }
  $summary = if ($summaryLine) { try { $summaryLine | ConvertFrom-Json -Depth 8 } catch { $null } } else { $null }
  $power = Get-BoardPower -Sampler $sampler -Summary $summary
  $power | ConvertTo-Json -Depth 4 | Set-Content "$Out\power.json"
  "record: board power over the measured frames (recorded, no limit): $(Format-BoardPower $power)"
  $reduced = 'reduced in {0:F1} s after the flight (the summary''s line and the board''s power)' -f $reduce.Elapsed.TotalSeconds
  "record: $reduced"
  if (Test-Path "$Out\state.txt") { $reduced | Add-Content "$Out\state.txt" }
  # Two things the capture needs are the machine's to give, and this tool never asks for either.
  # - The GPU's performance counters: the owner opened them to all users on this machine on his own
  #   decision (2026-11-30), and a metrics-only capture reads them without elevation since.
  # - The Vulkan trace: nsys installs its Vulkan layer by writing the layer's manifest into the
  #   registry before it starts the application, which an unelevated process may not do. On
  #   2026-11-30 an unelevated `nsys profile --trace=vulkan` stopped there, before engine-view
  #   started: "Failed to register Vulkan extension JSON file(s). This operation requires registry
  #   writing permissions." Without the layer there are no pass labels and nothing to join. The
  #   registration is on this machine since the owner's own elevated capture of that afternoon;
  #   the refusal is still read here for a machine, or an Nsight, where it is not.
  # Either refusal ends the record with exit 4 and nsys's own words; no agent elevates, writes a
  # registry key or changes a driver setting to get past it.
  # The wrapper writes state.txt first thing inside the lock: none means nothing flew, most likely the
  # lock not had within -LockTimeoutMinutes (gpu-lock.ps1 gives up and exits non-zero).
  if (-not (Test-Path "$Out\state.txt")) { "record: the flight never started (exit $code): the card's lock was not had within $LockTimeoutMinutes minutes, or the wrapper refused before it began"; exit 8 }
  if ($code -eq 6) { "record: refused before the launch, the machine not quiet: $(Get-Content "$Out\state.txt" -Raw)"; exit 6 }
  if ($code -eq 7) { "record: the warm-up flight failed, so nothing was captured; its last lines:"; Get-Content "$Out\warm.log" -Tail 4 -ErrorAction SilentlyContinue; exit 7 }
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

# ---- gate (T260; docs/ci/gate.md, "The card's occupancy by pass") ----
# The budget file's `occupancy` flights, each a budget run's scene and path flown once more with its
# own size and settings under `record` (zones on), read by starts into `<id>/occupancy.json` and
# `<id>/read.txt`, and gathered into `<Out>/occupancy.json`: metrics only, deciding nothing, so this
# action exits 0 whatever a flight did and says what it did in each entry's `state` (`recorded`;
# `not run` with its one line: no flight named, nsys absent, nsys refused for a permission, the
# machine not quiet; `no frames`: a capture the read by starts dealt nothing from; `failed`).
# **The raw files do not outlive the step**: a capture and its export hold the capturing process's
# whole environment, so each entry's `.nsys-rep`, export and `.sqlite` are deleted in a `finally`,
# on every way out, and the entry names what was deleted and its bytes.
if ($Action -eq 'gate') {
  $repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
  Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force
  Import-Module (Join-Path $PSScriptRoot 'lib/Gate.psm1') -Force
  if (-not $Budget) { $Budget = Join-Path $repo 'content/budgets/frame-budgets.json' }
  New-Item -ItemType Directory -Force $Out | Out-Null
  $Out = (Resolve-Path $Out).Path
  $clock = [Diagnostics.Stopwatch]::StartNew()
  $all = [ordered]@{ format = 'engine.gate-occupancy.v1'; started = (Get-Date).ToString('s'); budget = $Budget; state = 'none'; entries = @(); seconds = 0 }
  $plan = Read-FrameBudget -Path $Budget
  $flights = if ($plan.PSObject.Properties['occupancy']) { @($plan.occupancy) } else { @() }
  $isWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
  if (-not $Exe) { $Exe = Join-Path $repo ("build/$Preset/bin/engine-view" + $(if ($isWin) { '.exe' } else { '' })) }
  $nsysWhy = ''; try { $null = Find-Nsys } catch { $nsysWhy = "the capture tool is absent: $($_.Exception.Message)" }
  if ($flights.Count -eq 0) { $all.entries = @([ordered]@{ id = ''; state = 'not run'; why = "the budget file names no occupancy flight ($Budget)" }) }
  # The material pack is off as it is for the budgets' flights (frame-budget.ps1): a flight is a
  # function of the tree.
  $env:ENGINE_DEFAULT_MATERIALS = '0'
  $entries = foreach ($f in $flights) {
    $e = [ordered]@{ id = "$($f.id)"; run = "$($f.run)"; state = 'failed'; why = ''; lines = @(); quiet_wait = $null; seconds_lock_wait = $null; seconds_warm = $null; seconds_record = 0; seconds_read = 0
                     occupancy = $null; limits = $null; pair = $null; board_power = $null; raw_deleted = @(); raw_bytes = 0 }
    $dir = Join-Path $Out $e.id
    try {
      if ($nsysWhy) { $e.state = 'not run'; $e.why = $nsysWhy; continue }
      $r = @($plan.runs | Where-Object { $_.id -eq $f.run }) | Select-Object -First 1
      if (-not $r) { $e.why = "no run '$($f.run)' in the budget file"; continue }
      if (-not (Test-Path -LiteralPath $Exe)) { $e.why = "no engine-view at $Exe"; continue }
      New-Item -ItemType Directory -Force $dir | Out-Null
      # The run's prepare, as frame-budget.ps1 runs it (the static world's kit), when the budgets'
      # flight was carried and wrote nothing.
      if ($r.PSObject.Properties['prepare'] -and $r.prepare) {
        $tool = Join-Path (Split-Path $Exe) ("$(@($r.prepare)[0])" + $(if ($isWin) { '.exe' } else { '' }))
        Push-Location $repo
        try { $null = & $tool @(@($r.prepare) | Select-Object -Skip 1 | ForEach-Object { "$_" }) 2>&1; $pcode = $LASTEXITCODE } finally { Pop-Location }
        if ($pcode) { $e.why = "the run's prepare exited $pcode"; continue }
      }
      # The run's scene and path; the flight's own size, repeats and settings after the run's.
      $width = if ($f.PSObject.Properties['width']) { $f.width } else { $r.width }
      $height = if ($f.PSObject.Properties['height']) { $f.height } else { $r.height }
      $repeat = if ($f.PSObject.Properties['repeat']) { [int]$f.repeat } else { 1 }
      $warmup = if ($f.PSObject.Properties['warmup']) { [int]$f.warmup } else { 60 }
      $view = @('--scene', [IO.Path]::Combine($repo, $r.scene), '--width', "$width", '--height', "$height", '--repeat', "$repeat", '--warmup', "$warmup")
      if ($r.PSObject.Properties['views'] -and $r.views -and $r.views -ne 'single') { $view += @('--views', "$($r.views)") }
      if ($r.PSObject.Properties['args']) { $view += @($r.args | ForEach-Object { "$_" }) }
      if ($f.PSObject.Properties['args']) { $view += @($f.args | ForEach-Object { "$_" }) }
      # Named by a hashtable: an array splatted into a script passes '-Exe' as a value, not a name.
      $rec = @{ Exe = $Exe; Out = $dir; CameraPath = [IO.Path]::Combine($repo, $r.path); Delay = [int]$f.delay_s; Duration = [int]$f.duration_s
                EngineArgs = $view; MetricsOnly = [bool]($f.PSObject.Properties['metrics_only'] -and $f.metrics_only) }
      if ($f.PSObject.Properties['quiet']) { $rec.MinFreeGb = [double]$f.quiet.min_free_gb; $rec.MinCardFreeGb = [double]$f.quiet.min_card_free_gb; $rec.MaxBusyPct = [double]$f.quiet.max_busy_pct }
      # The warm-up flies inside the capture's own lock, before it (record -WarmFrames): one lease a flight.
      $rec.WarmFrames = if ($f.PSObject.Properties['warm_frames']) { [int]$f.warm_frames } else { 10 }
      # The card's lock is waited for 30 minutes, not the lock's own four hours: a column that decides
      # nothing does not hold a gate for a card someone else keeps (T260's read).
      $rec.LockTimeoutMinutes = if ($f.PSObject.Properties['lock_timeout_minutes']) { [int]$f.lock_timeout_minutes } else { 30 }
      # The bounded wait for a quiet machine, before the lock is asked for (T266): the flight's own
      # three figures, a look every `quiet.look_s` (30) for at most `quiet.wait_s` (300).
      $q = if ($f.PSObject.Properties['quiet']) { $f.quiet } else { $null }
      $qv = { param($n, $d) if ($q -and $q.PSObject.Properties[$n]) { [double]$q.$n } else { $d } }
      $wait = @{ MinFreeGb = (& $qv 'min_free_gb' $MinFreeGb); MinCardFreeGb = (& $qv 'min_card_free_gb' $MinCardFreeGb); MaxBusyPct = (& $qv 'max_busy_pct' $MaxBusyPct)
                 WaitSeconds = (& $qv 'wait_s' 300); LookSeconds = (& $qv 'look_s' 30); Smi = (Get-SmiCommand) }
      $e.quiet_wait = Wait-QuietCard @wait
      if (-not $e.quiet_wait.quiet) {
        $last = $e.quiet_wait.seen[-1]
        $e.state = 'not run'
        $e.why = "the machine was not quiet within $($e.quiet_wait.wait_s) s ($($e.quiet_wait.looks) looks $($e.quiet_wait.look_s) s apart; the last: the card $($last.busy_pct) % busy, $($last.card_free_gb) GB of it free, $($last.free_gb) GB of memory free; it needs $($e.quiet_wait.needs)); the lock was not asked for"
        continue
      }
      $t = [Diagnostics.Stopwatch]::StartNew(); $t0 = [datetimeoffset]::Now
      # `&`, not `pwsh -File`: an array argument survives only a call in this process.
      $said = @(& $PSCommandPath record @rec *>&1 | ForEach-Object { "$_" })
      $code = $LASTEXITCODE
      $e.seconds_record = [math]::Round($t.Elapsed.TotalSeconds, 1)
      $said | Where-Object { $_ -notmatch '^\s*(\[\d+/\d+\]\s*)?\[=*\s*\d+%' } | Set-Content -LiteralPath (Join-Path $dir 'record.txt')
      # What of that was the wait for the card: the wrapper's first line is stamped inside the lock.
      $st = Join-Path $dir 'state.txt'
      if (Test-Path -LiteralPath $st) {
        $m = [regex]::Match((Get-Content -LiteralPath $st -TotalCount 1), '^start (\S+)')
        if ($m.Success) { $e.seconds_lock_wait = [math]::Round(([datetimeoffset]::Parse($m.Groups[1].Value, [cultureinfo]::InvariantCulture) - $t0).TotalSeconds, 1) }
        $wl = Select-String -LiteralPath $st -Pattern '^warm-up exit (\d+) in ([0-9.]+) s' | Select-Object -First 1
        if ($wl) { $e.seconds_warm = [double]$wl.Matches[0].Groups[2].Value }
      }
      if ($code -eq 7) { $e.why = 'the warm-up flight failed, so nothing was captured'; $e.lines = @($said | Select-Object -Last 4); continue }
      if (Test-Path -LiteralPath (Join-Path $dir 'power.json')) { $e.board_power = Get-Content -LiteralPath (Join-Path $dir 'power.json') -Raw | ConvertFrom-Json }
      if ($code -eq 4) { $e.state = 'not run'; $e.why = 'nsys refused for want of a permission (never retried, never elevated)'; $e.lines = @($said | Where-Object { $_ -match 'ERR_|counter|privilege|permission|administrator|registry' } | Select-Object -First 6); continue }
      if ($code -eq 6) { $e.state = 'not run'; $e.why = 'the machine was not quiet enough at the launch'; $e.lines = @($said | Select-Object -Last 2); continue }
      if ($code -eq 8) { $e.state = 'not run'; $e.why = "the flight never started: the card's lock was not had within $($rec.LockTimeoutMinutes) minutes, or the wrapper refused"; $e.lines = @($said | Select-Object -Last 4); continue }
      if ($code -ne 0) { $e.why = "record exited $code"; $e.lines = @($said | Select-Object -Last 6); continue }
      $t = [Diagnostics.Stopwatch]::StartNew()
      $zj = Join-Path $dir 'occupancy.json'
      # Nsight's progress bars (`[===35%  ]`, one line a step) are left out of the kept text.
      $read = @(& $PSCommandPath read -Out $dir -ZonesJson $zj *>&1 | ForEach-Object { "$_" } | Where-Object { $_ -notmatch '^\s*(\[\d+/\d+\]\s*)?\[=*\s*\d+%' })
      $code = $LASTEXITCODE
      $e.seconds_read = [math]::Round($t.Elapsed.TotalSeconds, 1)
      $read | Set-Content -LiteralPath (Join-Path $dir 'read.txt')
      if (-not (Test-Path -LiteralPath $zj)) { $e.why = "read exited $code and wrote no table"; $e.lines = @($read | Select-Object -Last 6); continue }
      $e.occupancy = Get-Content -LiteralPath $zj -Raw | ConvertFrom-Json
      # The limit per pass (T262): judged where the flight names limits, quiet by the flight's own summary (T276).
      if ($f.PSObject.Properties['limits'] -and $f.limits) {
        $qf = Get-FlightQuiet -FramesFile (Join-Path $dir 'frames.jsonl')
        $e.limits = Test-OccupancyLimits -Occupancy $e.occupancy -Limits $f.limits -Quiet $qf.quiet -QuietWhy $qf.why
        # An over, and only an over, is flown again as a pair against the kept binary (T327): what the
        # pair settles decides the column, what it cannot leaves the limit's state.
        if ($Previous -and $e.limits.state -in 'red', 'inconclusive') {
          $e.pair = Invoke-OccupancyPair -Id $e.id -Dir $dir -Rec $rec -Wait $wait -Limits $f.limits -Plan $plan -Repo $repo -Before $e.limits.state -KeptDir $Previous
        }
      }
      if ($e.occupancy.state -eq 'dealt') { $e.state = 'recorded' }
      elseif ($e.occupancy.state -eq 'refused') { $e.why = "the read by starts refused: $($e.occupancy.why)" }
      else { $e.state = 'no frames'; $e.why = $e.occupancy.why }
    } catch {
      $e.state = 'failed'; $e.why = "$($_.Exception.Message)"
    } finally {
      $gone = @(Remove-CaptureRaw -Dir $dir)
      $e.raw_deleted = @($gone | ForEach-Object { $_.Name }); $e.raw_bytes = [long](($gone | Measure-Object Bytes -Sum).Sum)
      $e
    }
  }
  if ($flights.Count) { $all.entries = @($entries) }
  # The step's state over its flights' limits (T262): red if any is red, else inconclusive, else green;
  # none when no flight was judged. A flight paired against the kept binary (T327) is judged by what
  # the pair left, and the chains count only a column a pair turned green (Get-OccupancyStepVerdict).
  $sv = Get-OccupancyStepVerdict -Entries @($all.entries)
  $all.state = $sv.state
  $all.pair_chains = $sv.pair_chains
  $all.seconds = [math]::Round($clock.Elapsed.TotalSeconds, 1)
  [IO.File]::WriteAllText((Join-Path $Out 'occupancy.json'), ($all | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
  foreach ($e in $all.entries) {
    "occupancy $($e.id): $($e.state)$(if ($e.why) { ": $($e.why)" })"
    if ($e.Contains('pair') -and $e.pair) {
      "  pair against $(if ($e.pair.against) { $e.pair.against } else { 'no kept binary' }): $($e.pair.verdict), the column $($e.pair.state) (the limit read $($e.pair.state_before)): $($e.pair.why)"
      foreach ($row in @($e.pair.rows)) { "    $(Format-OccupancyPairRow $row)" }
    }
    if ($e.Contains('raw_deleted') -and $e.raw_deleted.Count) { "  raw files deleted: $($e.raw_deleted -join ', ') ($($e.raw_bytes) bytes)" }
  }
  "occupancy: $($all.seconds) s; $Out\occupancy.json"
  exit 0
}

# ---- read ----
# -DropRaw: the read, then the raw files deleted whatever it did (a refusal, a throw), and named.
if ($DropRaw) {
  Import-Module (Join-Path $PSScriptRoot 'lib/Gate.psm1') -Force
  $pass = @{} + $PSBoundParameters; $pass.Remove('DropRaw')
  $code = 1
  try { & $PSCommandPath @pass; $code = $LASTEXITCODE }
  finally {
    $gone = @(Remove-CaptureRaw -Dir $Out)
    "raw files deleted: $(if ($gone) { ($gone | ForEach-Object { '{0} ({1} bytes){2}' -f $_.Name, $_.Bytes, $(if ($_.Left) { " NOT deleted: $($_.Left)" }) }) -join ', ' } else { 'none' })"
  }
  exit $code
}
# **The reduction's seconds** (T287; bench.md, "What a read costs"): the read's wall clock by phase,
# printed as its last line and kept in -ZonesJson as `reduction`, so a gate's or a coordinator's
# read says what it cost the machine beside what it found. A phase is the time since the last one.
$script:readClock = [Diagnostics.Stopwatch]::StartNew(); $script:phaseAt = 0.0
$script:reduction = [ordered]@{ seconds = 0.0; phases = [ordered]@{}; export_bytes = 0L; lines = 0L; metric_rows = 0L; instants = 0 }
function Stop-Phase([string]$name) {
  $now = $script:readClock.Elapsed.TotalSeconds; $script:reduction.phases[$name] = [math]::Round($now - $script:phaseAt, 2); $script:phaseAt = $now
}
function Complete-Reduction {
  $script:reduction.seconds = [math]::Round($script:readClock.Elapsed.TotalSeconds, 2)
  if ($script:occ) { Save-Occupancy }
  'read: the reduction took {0:F1} s ({1}); {2:N0} bytes of export, {3:N0} lines, {4:N0} metric rows, {5:N0} instants' -f $script:reduction.seconds,
    ((@($script:reduction.phases.Keys) | ForEach-Object { '{0} {1:F1}' -f $_, $script:reduction.phases[$_] }) -join ', '),
    $script:reduction.export_bytes, $script:reduction.lines, $script:reduction.metric_rows, $script:reduction.instants
}
$nsys = if ($JsonlOnly) { '' } else { Find-Nsys }
$rep = Join-Path $Out 'profile.nsys-rep'
if (-not $JsonlOnly -and -not (Test-Path $rep)) { throw "no profile.nsys-rep in $Out" }
$jl = Join-Path $Out 'profile.jsonl'
if (-not (Test-Path $jl)) {
  & $nsys export --type jsonlines --force-overwrite=true -o $jl $rep
  if ($LASTEXITCODE) { throw "nsys export --type jsonlines failed ($LASTEXITCODE)" }
}
Stop-Phase 'export'
# Nsight's own sum of the labels, for a person to read beside the table: opt-in (T287), because
# `nsys stats` exports the whole report to SQLite first (600 MB beside a forest capture's 2.1 GB
# jsonl), a second full export of the capture that nothing here reads.
if ($Stats -and -not $JsonlOnly) { & $nsys stats --report vulkan_gpu_marker_sum --format csv --force-overwrite=true -o (Join-Path $Out 'stats') $rep | Out-Null }
Stop-Phase 'stats'
$script:reduction.export_bytes = (Get-Item -LiteralPath $jl).Length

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
#
# **The pass is C#, compiled once a process** (T287; bench.md, "What a read costs"). The same loop in
# PowerShell cost about 125 us a line whatever the line, inside a function or not (a statement is
# that dear), so a forest capture's 2.1 GB export took some 40 minutes of one core; the C# reader
# streams it at about 1.6 us a line (21 MB in 0.27 s, against 21.1 s) for a compile of about a
# second. It keeps the PowerShell loop's rules exactly: a table is the text after the line's first
# `"table":"`, every table counted and its first row's columns listed, a GPU_METRICS row read by the
# same four patterns (the first parsed whole, as before) and kept when it has a timestamp, a metric
# id and a value, a VULKAN_WORKLOAD row a label when its textId, start and end are there and not
# null. What it does not read it does not keep: the metric samples, the labels and the few rows the
# PowerShell below still reads (the metric names, the strings, the session's start) are all it
# returns, so memory is the samples' and not the export's.
if (-not ('EngineNsys.ExportReader' -as [type])) {
  Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;
namespace EngineNsys {
  public sealed class TableSeen { public string Name; public long Count; public string[] Columns; }
  public sealed class Export {
    public List<TableSeen> Tables = new List<TableSeen>();
    public List<string> MetricKeys = new List<string>();
    public long[] Ts; public int[] Ms; public double[] Vs;
    public long[] LabelStart; public long[] LabelEnd; public string[] LabelText;
    public List<string> Kept = new List<string>();
    public long Lines; public long MetricRows; public long Workloads;
  }
  public static class ExportReader {
    static readonly Regex Ts = new Regex("\"timestamp\":(-?\\d+)", RegexOptions.Compiled);
    static readonly Regex Id = new Regex("\"metricId\":(\\d+)", RegexOptions.Compiled);
    static readonly Regex Val = new Regex("\"value\":(-?[0-9.]+(?:[eE][-+]?\\d+)?)", RegexOptions.Compiled);
    static readonly Regex Ty = new Regex("\"typeId\":(\\d+)", RegexOptions.Compiled);
    const string MetricRow = "\"table\":\"GPU_METRICS\"";
    static bool Has(JsonElement o, string k, out JsonElement v) { return o.TryGetProperty(k, out v) && v.ValueKind != JsonValueKind.Null; }
    public static Export Read(string path) {
      var x = new Export();
      var seen = new Dictionary<string, TableSeen>(StringComparer.Ordinal);
      var index = new Dictionary<string, int>(StringComparer.Ordinal);
      var ts = new List<long>(); var ms = new List<int>(); var vs = new List<double>();
      var ls = new List<long>(); var le = new List<long>(); var lt = new List<string>();
      bool seenMetricRow = false;
      using (var reader = new StreamReader(path)) {
        string line;
        while ((line = reader.ReadLine()) != null) {
          x.Lines++;
          if (line.Length < 2) continue;
          if (seenMetricRow && line.Contains(MetricRow)) {
            x.MetricRows++;
            var a = Ts.Match(line); var b = Id.Match(line); var c = Val.Match(line);
            if (a.Success && b.Success && c.Success) {
              var d = Ty.Match(line);
              string key = (d.Success ? d.Groups[1].Value : "") + "/" + b.Groups[1].Value;
              int k; if (!index.TryGetValue(key, out k)) { k = index.Count; index[key] = k; x.MetricKeys.Add(key); }
              ts.Add(long.Parse(a.Groups[1].Value, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture)); ms.Add(k);
              vs.Add(double.Parse(c.Groups[1].Value, CultureInfo.InvariantCulture));
            }
            continue;
          }
          int i = line.IndexOf("\"table\":\"", StringComparison.Ordinal);
          string t = i < 0 ? "(untagged)" : line.Substring(i + 9, line.IndexOf('"', i + 9) - i - 9);
          TableSeen s; bool known = seen.TryGetValue(t, out s);
          if (!known) { s = new TableSeen { Name = t, Count = 0, Columns = new string[0] }; seen[t] = s; x.Tables.Add(s); }
          s.Count++;
          if (known && t != "TARGET_INFO_GPU_METRICS" && t != "StringIds" && t != "VULKAN_WORKLOAD") continue;
          if (t == "GPU_METRICS") { seenMetricRow = true; x.MetricRows++; }
          using (var doc = JsonDocument.Parse(line)) {
            var o = doc.RootElement;
            if (!known) { var cols = new List<string>(); foreach (var p in o.EnumerateObject()) cols.Add(p.Name); s.Columns = cols.ToArray(); }
            JsonElement v1, v2, v3, v4;
            if (t == "GPU_METRICS") {
              if (Has(o, "timestamp", out v1) && Has(o, "metricId", out v2) && Has(o, "value", out v3)) {
                string key = (Has(o, "typeId", out v4) ? v4.ToString() : "") + "/" + v2.ToString();
                int k; if (!index.TryGetValue(key, out k)) { k = index.Count; index[key] = k; x.MetricKeys.Add(key); }
                ts.Add(v1.GetInt64()); ms.Add(k); vs.Add(v3.GetDouble());
              }
            } else if (t == "VULKAN_WORKLOAD") {
              if (Has(o, "textId", out v1) && Has(o, "start", out v2) && Has(o, "end", out v3)) { ls.Add(v2.GetInt64()); le.Add(v3.GetInt64()); lt.Add(v1.ToString()); }
              else x.Workloads++;
            } else if (t == "TARGET_INFO_GPU_METRICS" || t == "StringIds" || t == "TARGET_INFO_SESSION_START_TIME") {
              x.Kept.Add(line);
            }
          }
        }
      }
      x.Ts = ts.ToArray(); x.Ms = ms.ToArray(); x.Vs = vs.ToArray();
      x.LabelStart = ls.ToArray(); x.LabelEnd = le.ToArray(); x.LabelText = lt.ToArray();
      return x;
    }
    // One row a sampling instant (NaN where a metric has no sample), the instants in time order: the
    // samples sorted by timestamp with Array.Sort, as the PowerShell did, each value written at its
    // metric's column, a later sample of one metric at one instant over an earlier.
    public static List<double[]> Rows(List<long> ts, List<int> ms, List<double> vs, int nCols, List<long> times) {
      var keys = ts.ToArray(); var order = new int[keys.Length];
      for (int i = 0; i < order.Length; i++) order[i] = i;
      Array.Sort(keys, order);
      var rows = new List<double[]>();
      int k = 0;
      while (k < order.Length) {
        long t = keys[k]; var row = new double[nCols];
        for (int c = 0; c < nCols; c++) row[c] = double.NaN;
        while (k < order.Length && keys[k] == t) { row[ms[order[k]]] = vs[order[k]]; k++; }
        rows.Add(row); times.Add(t);
      }
      return rows;
    }
    // A column of the instants' rows, NaN left out, sorted ascending: what the read by starts' `$pick`
    // looked a percentile up in, built in one pass rather than one PowerShell loop a percentile.
    public static double[] Sorted(List<double[]> rows, int c) {
      var l = new List<double>(rows.Count);
      foreach (var r in rows) { if (!double.IsNaN(r[c])) l.Add(r[c]); }
      l.Sort();
      return l.ToArray();
    }
  }
  // **A frame record's `zones_ns` block, read apart from the record** (R289;
  // docs/experiments/frame-waits-on-the-card.md, "17. The zones on every record"). A zone is three numbers, and
  // PowerShell's JSON makes an object of each, so a file with zones cost a reader that wants a
  // record's times a tenth or more of its read for numbers it dropped. The block is cut from the
  // line before the line is parsed (`WithoutZones`), and read here, by itself, for the few records
  // whose zones are dealt.
  public sealed class FrameZone { public string name; public double start_ms; public double ms; }
  public sealed class FrameZoneSet { public FrameZone[] Zones; public int Unnamed = -1; public long Dropped; }
  public static class FrameLine {
    const string Key = "\"zones_ns\":{";
    const string NoNames = "{\"added\":[]";
    // The block's first and last brace; false where the line has none (null, version 3, no GPU
    // block) or is cut short inside it. A brace inside a zone's name is text and not counted.
    static bool Block(string line, out int open, out int close) {
      open = -1; close = -1;
      int at = line.IndexOf(Key, StringComparison.Ordinal);
      if (at < 0) return false;
      int depth = 0; bool text = false;
      for (int i = at + Key.Length - 1; i < line.Length; i++) {
        char c = line[i];
        if (text) { if (c == '\\') i++; else if (c == '"') text = false; }
        else if (c == '"') text = true;
        else if (c == '{') depth++;
        else if (c == '}') { depth--; if (depth == 0) { open = at + Key.Length - 1; close = i; return true; } }
      }
      return false;
    }
    // The line as the same frame would have written it with no zones: `"zones_ns":null`.
    public static string WithoutZones(string line) {
      int open, close;
      if (!Block(line, out open, out close)) return line;
      return line.Substring(0, open) + "null" + line.Substring(close + 1);
    }
    // The names a line adds to its file's table, in order. The writer adds a name to one file once
    // (`renderer::ZoneNames`), so a name the table already holds is a second file joined to the
    // first: that line starts a new table. True when it did (the first table included), so the
    // caller counts the file's tables.
    public static bool AddNames(string line, List<string> table) {
      int at = line.IndexOf(Key, StringComparison.Ordinal);
      if (at < 0 || string.CompareOrdinal(line, at + Key.Length - 1, NoNames, 0, NoNames.Length) == 0) return false;
      int open, close;
      if (!Block(line, out open, out close)) return false;
      var names = new List<string>();
      using (var doc = JsonDocument.Parse(line.Substring(open, close - open + 1))) {
        JsonElement added;
        if (doc.RootElement.TryGetProperty("added", out added)) { foreach (var n in added.EnumerateArray()) names.Add(n.GetString()); }
      }
      if (names.Count == 0) return false;
      bool fresh = table.Count == 0;
      foreach (var n in names) { if (table.Contains(n)) { table.Clear(); fresh = true; break; } }
      table.AddRange(names);
      return fresh;
    }
    // A line's zones by name, each start and length in milliseconds from the record's nanoseconds,
    // whichever version wrote them: FrameGpu version 5's `gap_ns` (each start the gap from the end of
    // the zone before it, summed modulo 2^32: schemas/scene.schema, `FrameZones`) or version 4's
    // `start_ns` (each start whole). An index the table does not hold is a fault: `Unnamed` says
    // which, and no zone comes back. A block in neither form, or whose lists differ in length, is
    // not one this reader knows, and it throws rather than read it wrongly.
    public static FrameZoneSet Zones(string line, List<string> table) {
      var read = new FrameZoneSet { Zones = new FrameZone[0] };
      int open, close;
      if (!Block(line, out open, out close)) return read;
      using (var doc = JsonDocument.Parse(line.Substring(open, close - open + 1))) {
        var o = doc.RootElement;
        JsonElement name, gap, whole, length, dropped;
        if (o.TryGetProperty("dropped", out dropped)) read.Dropped = dropped.GetInt64();
        bool gaps = o.TryGetProperty("gap_ns", out gap);
        bool starts = o.TryGetProperty("start_ns", out whole);
        if (gaps == starts || !o.TryGetProperty("name", out name) || !o.TryGetProperty("ns", out length))
          throw new InvalidDataException("a frame record's zones_ns is in neither form this reader knows (name, ns and one of gap_ns and start_ns)");
        var at = gaps ? gap : whole;
        int count = name.GetArrayLength();
        if (at.GetArrayLength() != count || length.GetArrayLength() != count)
          throw new InvalidDataException("a frame record's zones_ns holds lists of different lengths");
        var zones = new FrameZone[count];
        uint end = 0;
        for (int k = 0; k < count; k++) {
          int i = name[k].GetInt32();
          if (i >= table.Count) { read.Zones = new FrameZone[0]; read.Unnamed = i; return read; }
          uint n = length[k].GetUInt32();
          uint s = unchecked((uint)at[k].GetInt64());
          if (gaps) s = unchecked(end + s);
          end = unchecked(s + n);
          zones[k] = new FrameZone { name = table[i], start_ms = s / 1e6, ms = n / 1e6 };
        }
        read.Zones = zones;
      }
      return read;
    }
  }
}
'@
}
$export = [EngineNsys.ExportReader]::Read((Resolve-Path -LiteralPath $jl).Path)
$tables = [ordered]@{}
foreach ($tb in $export.Tables) { $tables[$tb.Name] = @{ count = $tb.Count; columns = @($tb.Columns) } }
$strings = @{}; $names = @{}; $metricIndex = @{}
for ($q = 0; $q -lt $export.MetricKeys.Count; $q++) { $metricIndex[$export.MetricKeys[$q]] = $q }
$ts = [Collections.Generic.List[long]]::new($export.Ts); $ms = [Collections.Generic.List[int]]::new($export.Ms); $vs = [Collections.Generic.List[double]]::new($export.Vs)
$labels = [Collections.Generic.List[object]]::new(); $workloads = $export.Workloads; $sessionStart = $null; $sessionClockNs = 0L
for ($q = 0; $q -lt $export.LabelStart.Length; $q++) { $labels.Add(@($export.LabelStart[$q], $export.LabelEnd[$q], $export.LabelText[$q])) }
$metricRows = $export.MetricRows; $nLines = $export.Lines
$tmp = [Text.Json.JsonElement]::new()   # typed, so TryGetProperty's out parameter binds
function Has($o, $k) { return $o.TryGetProperty($k, [ref]$script:tmp) -and $script:tmp.ValueKind -ne [Text.Json.JsonValueKind]::Null }
# The few rows the reader handed back, read here as before (names, strings, the session's start).
foreach ($line in $export.Kept) {
  $i = $line.IndexOf('"table":"')
  $t = $line.Substring($i + 9, $line.IndexOf('"', $i + 9) - $i - 9)
  $doc = [Text.Json.JsonDocument]::Parse($line); $o = $doc.RootElement
  switch ($t) {
    'TARGET_INFO_GPU_METRICS' {
      if ((Has $o 'metricId') -and (Has $o 'metricName')) {
        $dev = if (Has $o 'typeId') { $tmp.ToString() } else { '' }
        $names["$dev/" + $o.GetProperty('metricId').ToString()] = $o.GetProperty('metricName').GetString()
      }
    }
    'TARGET_INFO_SESSION_START_TIME' {
      if (Has $o 'localTime') { $sessionStart = [datetime]::Parse($o.GetProperty('localTime').GetString(), [Globalization.CultureInfo]::InvariantCulture) }
      # The session's start on the host's performance counter, in ns (R285: 504807297369600 on
      # 2026-11-30 16:57, 5.8 days after the machine's restart): the clock the frame record's
      # `gpu_frame.first_ns` is on, so the capture's own times tie to the records' with no anchor.
      if (Has $o 'systemClockNs') { $sessionClockNs = $tmp.GetInt64() }
    }
    'StringIds' { if ((Has $o 'id') -and (Has $o 'value')) { $strings[$o.GetProperty('id').ToString()] = $o.GetProperty('value').GetString() } }
  }
  $doc.Dispose()
}
$export = $null
Stop-Phase 'parse'
$script:reduction.lines = $nLines; $script:reduction.metric_rows = $ts.Count
if ($tables.Contains('GPU_METRICS')) { $tables['GPU_METRICS'].count = $metricRows }
$missing = @()
if (-not $tables.Contains('TARGET_INFO_GPU_METRICS')) { $missing += 'GPU metrics (no TARGET_INFO_GPU_METRICS: the capture sampled none; were the counters readable?)' }
elseif ($ts.Count -eq 0) { $missing += 'GPU metric samples (GPU_METRICS rows with timestamp, metricId, value)' }
# No Vulkan trace at all is a metrics-only capture (`record -MetricsOnly`): read without labels,
# below. A trace that holds no label is a capture that meant to label and did not.
$labelFree = -not $tables.Contains('VULKAN_WORKLOAD')
if ($labelFree) { }
elseif ($labels.Count -eq 0) { $missing += "the render graph's labels on the GPU (VULKAN_WORKLOAD rows with a textId; $workloads workloads had none: was renderer.graph.labels on, and the device's debug_labels?)" }
if ($missing.Count -gt 0) {
  'The export does not hold what the join needs. Missing: ' + ($missing -join '; ')
  'Tables found (rows, columns):'
  foreach ($k in $tables.Keys) { "  {0} ({1}): {2}" -f $k, $tables[$k].count, ($tables[$k].columns -join ', ') }
  Complete-Reduction
  exit 3
}
$metricName = @{}; foreach ($kv in $metricIndex.GetEnumerator()) { $metricName[$kv.Value] = $(if ($names.ContainsKey($kv.Key)) { $names[$kv.Key] } else { "metric $($kv.Key)" }) }

# **The counter sets, one table** (T267): the columns a pass is read by, by the names each set gives
# them. An exported name is the set's metric and one of its sub-metrics in brackets, read for the
# general set from its export on 2026-11-30 and for the top-level set from the install's
# `GpuMetrics\gb20x-top.config` (read as text, 2026-12-02; no export of it was read: a capture holds its
# environment). The general set samples warps in flight as a share of the slots, `[Throughput %]`; the
# top-level set as `[Occupancy %]` of the peak sustained warps, compute split by queue (sync and async,
# summed here), and has no SMs-active metric. Warps in flight is the kinds summed, each a share of the
# SMs' warp slots. `memory`: the columns printed by zone where the set has them (only the top-level set
# reads the L1's and the L2's hits and the local-and-global traffic). A set is the first whose SM issue
# metric the export holds; none matching leaves every column n/a (no name of either set is read) and
# says so.
$metricSets = [ordered]@{
  'gb20x' = [ordered]@{ about = "GB20x's general set"
    issue = '^SM Issue \[Throughput %\]'; vtg = '^Vertex/Tess/Geometry Warps in Flight \[Throughput %\]'; pixel = '^Pixel Warps in Flight \[Throughput %\]'
    compute = @('^Compute Warps in Flight \[Throughput %\]'); unal = 'Unallocated Warps.*\[Throughput %\]'; active = '^SMs Active \[Throughput %\]'
    dread = '^DRAM Read Bandwidth \[Throughput %\]'; dwrite = '^DRAM Write Bandwidth \[Throughput %\]'; memory = [ordered]@{} }
  'gb20x-top' = [ordered]@{ about = "GB20x's top-level overview"
    issue = '^SM Issue Stage Throughput \[Throughput %\]'; vtg = '^Vertex/Tess/Geometry Warps \[Occupancy %\]'; pixel = '^Pixel Warps \[Occupancy %\]'
    compute = @('^Sync CS SM Warps \[Occupancy %\]', '^Async CS SM Warps \[Occupancy %\]'); unal = '^Unallocated Warps in Active SMs \[Occupancy %\]'; active = ''
    dread = '^VRAM Read Bandwidth \[Throughput %\]'; dwrite = '^VRAM Write Bandwidth \[Throughput %\]'
    memory = [ordered]@{
      'L1 local+global' = '^L1TEX Local\+Global Data-Stage Throughput \[Throughput %\]'; 'L1 tag hit' = '^L1TEX Tag-Stage Bandwidth \(hit\) \[Throughput %\]'
      'L1 tag miss' = '^L1TEX Tag-Stage Bandwidth \(miss\) \[Throughput %\]'; 'L2 hit from L1 reads' = '^VidL2 Sector Hit-Rate from L1TEX Reads \[Ratio %\]'
      'L2 hit' = '^VidL2 Sector Hit-Rate \[Ratio %\]'; 'RT core' = '^RTCORE Throughput \[Throughput %\]'; 'pixel registers' = '^Pixel Register Allocation \[Occupancy %\]' }
    inst = [ordered]@{
      'inst requests %' = '^GCC Inst Bandwidth \[Throughput %\]'; 'inst misses %' = '^GCC Inst Miss Bandwidth \[Throughput %\]'
      'inst requests GB/s' = '^GCC Inst Bandwidth \[GB/s\]'; 'inst misses GB/s' = '^GCC Inst Miss Bandwidth \[GB/s\]'; 'constant hit' = '^GCC Constant Hit-Rate \[Ratio %\]' } }
}
# `inst` (T341): the instruction traffic the SMs' own instruction caches (the ICC) send on to the GCC,
# the mid-level cache between the SMs' small caches and the L2, and the part of it that misses the GCC
# too, each as a share of the GCC's 128-byte-a-cycle instruction throughput and as GB/s, beside the
# GCC's constant hit rate (the set has no instruction hit rate). Names as two forest captures of
# 2026-12-10 exported them. Printed in a table of their own, with the share of requests that missed
# (misses over requests, summed over the zone's instants, the GB/s form where both are there), only
# when the export holds at least one: a capture without them reads as it did before them.
function Find-Metric($pattern) { if (-not $pattern) { return -1 }; foreach ($kv in $metricName.GetEnumerator()) { if ($kv.Value -match $pattern) { return $kv.Key } }; return -1 }
$setName = ''; foreach ($k in $metricSets.Keys) { if ((Find-Metric $metricSets[$k].issue) -ge 0) { $setName = $k; break } }
# No set known reads no name at all, so every column is n/a as the set line says.
$set = if ($setName) { $metricSets[$setName] } else { [ordered]@{ about = ''; issue = ''; vtg = ''; pixel = ''; compute = @(); unal = ''; active = ''; dread = ''; dwrite = ''; memory = [ordered]@{} } }
$col = [ordered]@{}
foreach ($k in 'issue', 'vtg', 'pixel', 'unal', 'active', 'dread', 'dwrite') { $col[$k] = Find-Metric $set[$k] }
# Two derived columns after the metrics in every row: compute warps (the set's kinds summed) and all
# warps in flight (vtg, pixel and compute summed). A sum is read only when the export holds every kind
# the set names: one missing makes it n/a, never the rest's sum, which would pass for a measurement
# (the top-level set's names come from its config, not from an export).
$computeAll = @($set.compute | ForEach-Object { Find-Metric $_ })
$computeSrc = @(if ($computeAll.Count -and $computeAll -notcontains -1) { $computeAll })
$warpSrc = @(if ($col.vtg -ge 0 -and $col.pixel -ge 0 -and $computeSrc.Count) { @($col.vtg, $col.pixel) + $computeSrc })
$nCols = $metricIndex.Count + 2; $computeCol = $metricIndex.Count; $warpCol = $metricIndex.Count + 1
$col['compute'] = if ($computeSrc.Count) { $computeCol } else { -1 }
$mem = [ordered]@{}; foreach ($k in $set.memory.Keys) { $mem[$k] = Find-Metric $set.memory[$k] }
$memFound = @($mem.Values | Where-Object { $_ -ge 0 }).Count
$inst = [ordered]@{}; if ($set.Contains('inst')) { foreach ($k in $set.inst.Keys) { $inst[$k] = Find-Metric $set.inst[$k] } }
$instFound = @($inst.Values | Where-Object { $_ -ge 0 }).Count
# The miss share's two sources: the GB/s pair where the export holds both, else the throughput pair.
$instPair = @(foreach ($p in @(@('inst requests GB/s', 'inst misses GB/s'), @('inst requests %', 'inst misses %'))) { if ($instFound -and $inst[$p[0]] -ge 0 -and $inst[$p[1]] -ge 0) { , @($inst[$p[0]], $inst[$p[1]]) } })
function Set-Derived([double[]]$row) {
  $s = [double]::NaN; foreach ($c in $computeSrc) { if (-not [double]::IsNaN($row[$c])) { $s = $(if ([double]::IsNaN($s)) { $row[$c] } else { $s + $row[$c] }) } }
  $row[$computeCol] = $s
  $w = $(if ($warpSrc.Count) { 0.0 } else { [double]::NaN }); foreach ($c in $warpSrc) { if (-not [double]::IsNaN($row[$c])) { $w += $row[$c] } }; $row[$warpCol] = $w
}
"metric set: $(if ($setName) { "$setName ($($set.about)): $(@($col.Values | Where-Object { $_ -ge 0 }).Count) of the reader's 8 columns$(if ($set.memory.Count) { ", $memFound of its $($set.memory.Count) memory columns" })$(if ($instFound) { ", $instFound of its $($inst.Count) instruction columns ($(@($inst.Keys | Where-Object { $inst[$_] -ge 0 } | ForEach-Object { $metricName[$inst[$_]] }) -join '; '))" })" } else { "none the reader knows (no SM issue metric of $(@($metricSets.Keys) -join ' or ')): every column reads n/a" })"

# ---- the read by starts (R285; docs/subsystems/bench.md, "The read by starts") ----
# A frame record of FrameGpu version 3 carries the frame's first mark on the host's clock
# (`gpu_frame.first_ns`) and every timer zone with its start from that mark (`gpu_frame.zones`), so
# every sampling instant can be given to the zone that held it, compute passes included, with no
# label. The capture's own times are ns from its session's start, and the session's start is on the
# host's performance counter (`systemClockNs`), the clock `first_ns` is on: the two tie with no
# anchor. The tie is checked, not assumed: against the labels' GPU ranges where the capture holds
# them, else against the resolve's run of pixel warps; a check that finds the clocks more than
# -TieToleranceMs apart shifts the zones by what it found (anchored on the resolve), and records
# with no first mark (an uncalibrated device) or a capture with no session clock fall back to one
# frame's layout, the zones' median offsets from the resolve's start, placed at every run of pixel
# warps (the label-free read's anchor). Where in its sample period an instant's timestamp stands is
# inferred, not documented: by default (-SampleAt start) at the period's start, so the instant is
# dealt half a period after it; -SampleAt mid half a period before it, -SampleAt end at it. The check
# never reads "tied" on no evidence: with fewer resolve labels or runs within reach of a recorded
# resolve than half the recorded frames the tie is said to be unchecked and the tables say so, and a
# check finding the clocks past -MaxSkewMs apart, or spread wider than -TieToleranceMs, refuses
# (exit 3). An offset of whole frames plus a small one reads as the small one; that is not found.
function Get-Q([Collections.Generic.List[double]]$l, [double]$p) { if ($l.Count -eq 0) { return [double]::NaN }; return $l[[int][math]::Floor($p * ($l.Count - 1))] }
# The read by starts as data (-ZonesJson; the gate's recorded column, T260): `dealt` with the tie's
# words and the by-zone rows, or `none` with the one line that says why nothing was dealt, or
# `refused` with the refusal. Numbers rounded as the table prints them; JSON is culture-free.
$script:occ = [ordered]@{ state = 'none'; why = ''; tie = ''; tie_checked = $false; frames = 0; instants = 0; frame_ms = $null; sample_at = $SampleAt; metric_set = $setName; zones = @()
                          reduction = $script:reduction }
function Save-Occupancy { if ($ZonesJson) { [IO.File]::WriteAllText($ZonesJson, ($script:occ | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false)) } }
function Set-OccWhy([string]$text) { $script:occ.why = $text; return $text }
# A record's zones come in one shape, a name, `start_ms` and `ms` each, whichever version wrote them
# (R289; frame-waits-on-the-card.md §17): `zones_ns` through EngineNsys.FrameLine (FrameGpu version
# 5's gaps and version 4's whole starts, each zone a name index into the file's table, which every
# record's `added` builds in the records' order), or version 3's `zones`, whose entries are that
# shape already. The two older forms are read for a present need, not for compatibility: a kept
# binary that the gate and the after-merge flights pair against writes what it was built to write.
# When no kept binary that writes a version is still a reference, its form goes from here (bench.md,
# "The read by starts").
function Invoke-ByStarts {
  $framesFile = Join-Path $Out 'frames.jsonl'
  if (-not (Test-Path $framesFile)) { $null = Set-OccWhy 'no frames.jsonl beside the capture: no frame records to deal by'; return }
  $times = [Collections.Generic.List[long]]::new()
  $rows = [EngineNsys.ExportReader]::Rows($ts, $ms, $vs, $nCols, $times)   # in C# (T287)
  foreach ($row in $rows) { Set-Derived $row }
  Stop-Phase 'instants'; $script:reduction.instants = $rows.Count
  if ($rows.Count -lt 2) { $null = Set-OccWhy "the capture holds $($rows.Count) sampling instants, under the two a period needs"; return }
  $dts = [Collections.Generic.List[double]]::new(); for ($k = 1; $k -lt $times.Count; $k++) { $dts.Add($times[$k] - $times[$k - 1]) }
  $dts.Sort(); $period = Get-Q $dts 0.5
  # An instant is dealt at its timestamp less this. 'start' is the default because the resolve's runs
  # of pixel warps begin before its zone does by their timestamps (the desert, 2026-11-30:
  # frame-waits-on-the-card.md §9), which a sample stamped at its period's start reads and one
  # stamped at its end does not.
  $shift = switch ($SampleAt) { 'end' { 0.0 } 'mid' { $period / 2 } default { - $period / 2 } }
  $tLo = $times[0]; $tHi = $times[$times.Count - 1]
  if ($FromS -gt 0) { $tLo = $times[0] + [long]($FromS * 1e9) }; if ($ToS -gt 0) { $tHi = $times[0] + [long]($ToS * 1e9) }
  # The records: only the frames whose first mark falls in the capture's window are parsed whole.
  $reFirst = [regex]'"first_ns":(-?\d+)'
  $frames = [Collections.Generic.List[object]]::new(); $withZones = 0; $uncal = 0; $emptyZones = 0; $dropped = 0
  # The file's table of zone names (since version 4, R289): every line's names join it in the lines'
  # order, a line outside the window included, so an index read later finds its name.
  $zoneTable = [Collections.Generic.List[string]]::new(); $segments = 0
  $lo = $sessionClockNs + $tLo - 100000000; $hi = $sessionClockNs + $tHi
  foreach ($l in [IO.File]::ReadLines($framesFile)) {
    $packed = $l.Contains('"zones_ns":{')
    if ($packed -and [EngineNsys.FrameLine]::AddNames($l, $zoneTable)) { $segments++ }
    if (-not $packed -and -not $l.Contains('"zones":[{')) { if ($l.Contains('"gpu_frame"')) { $emptyZones++ }; continue }
    $m = $reFirst.Match($l); $f = if ($m.Success) { [long]$m.Groups[1].Value } else { 0L }
    $withZones++
    if ($f -eq 0) { $uncal++ } elseif ($sessionClockNs -gt 0 -and ($f -lt $lo -or $f -gt $hi)) { continue }
    $j = [EngineNsys.FrameLine]::WithoutZones($l) | ConvertFrom-Json -Depth 8
    if ($null -eq $j.PSObject.Properties['frame'] -or -not $j.gpu_frame) { continue }
    $zones = @(); $unnamed = -1; $unread = ''
    if ($packed) {
      try { $block = [EngineNsys.FrameLine]::Zones($l, $zoneTable); $dropped += $block.Dropped; $unnamed = $block.Unnamed; $zones = $block.Zones }
      catch { $unread = $_.Exception.GetBaseException().Message }
    }
    elseif ($null -ne $j.gpu_frame.PSObject.Properties['zones'] -and $j.gpu_frame.zones) { $zones = @($j.gpu_frame.zones) }
    if ($unnamed -ge 0 -or $unread) {
      $script:occ.segments = $segments
      $which = if ($null -ne $j.PSObject.Properties['repeat']) { "frame $($j.frame) of repeat $($j.repeat)" } else { "frame $($j.frame)" }
      if ($unread) { Set-OccWhy "The read by starts refuses the record of ${which}: $unread. A later version of the record needs a later reader; nothing dealt." }
      else { Set-OccWhy "The read by starts refuses: the record of $which names zone index $unnamed, which the file's table does not hold (it holds $($zoneTable.Count) names, of $segments tables so far): the line that named it is missing or the file was cut. No name is guessed; nothing dealt." }
      $script:occ.state = 'refused'; Stop-Phase 'records'; Complete-Reduction
      exit 3
    }
    if ($zones.Count -eq 0) { continue }
    $frames.Add([pscustomobject]@{ first = $f; span = [double]$j.gpu_frame.span_ms; zones = $zones })
  }
  Stop-Phase 'records'
  $script:occ.segments = $segments
  ''
  if ($segments -gt 1) { "The read by starts: the records name their zones in $segments tables (a name added a second time starts a new one: files joined into one)." }
  if ($dropped -gt 0) { "The read by starts: $dropped zones of the frames read were left out of their records (FrameZones.dropped: a name past the file's 256, or a start or a length past 4.29 s); they are in no zone below." }
  if ($withZones -eq 0) { Set-OccWhy "The read by starts: the frame records carry no zone starts ($emptyZones records with a GPU block and no zones: recorded without renderer.frame.zones, which ``record`` turns on, or before FrameGpu version 3); nothing to deal by start."; return }
  # The resolve's runs of pixel warps (no vtg warps), as the label-free fold finds them.
  $runs = [Collections.Generic.List[long]]::new(); $start = -1L; $last = -1L
  for ($k = 0; $k -lt $rows.Count; $k++) {
    $r = $rows[$k]; $px = if ($col.pixel -ge 0) { $r[$col.pixel] } else { 0 }; $vt = if ($col.vtg -ge 0) { $r[$col.vtg] } else { 0 }
    if ($px -ge $KindThreshold -and -not ($vt -ge $KindThreshold)) {
      if ($start -ge 0 -and ($times[$k] - $last) -le 2.5 * $period) { $last = $times[$k] }
      else { if ($start -ge 0 -and ($last + $period - $start) / 1e6 -ge $MinRunMs) { $runs.Add($start) }; $start = $times[$k]; $last = $times[$k] }
    }
  }
  if ($start -ge 0 -and ($last + $period - $start) / 1e6 -ge $MinRunMs) { $runs.Add($start) }
  $isResolve = { param($n) $n -match '^resolve(\.\d+)?$' }   # a surround's resolve zones are resolve.1, resolve.2
  if ($sessionClockNs -gt 0 -and $uncal -eq 0 -and $frames.Count -eq 0) {
    Set-OccWhy "The read by starts: the tie is not checked: none of the $withZones records' first marks falls in the capture's window on the session clock (systemClockNs $sessionClockNs): the capture holds no recorded frame, or the two clocks are further apart than it is long. Nothing dealt."
    return
  }
  $tied = $sessionClockNs -gt 0 -and $uncal -eq 0 -and $frames.Count -gt 0
  $mode = ''; $offset = 0L
  $zs = [Collections.Generic.List[double]]::new(); $ze = [Collections.Generic.List[double]]::new(); $zn = [Collections.Generic.List[string]]::new()
  $fs = [Collections.Generic.List[double]]::new(); $fe = [Collections.Generic.List[double]]::new()
  if ($tied) {
    $offset = $sessionClockNs
    # Every resolve zone's start on the capture's clock, for the check.
    $rz = [Collections.Generic.List[double]]::new()
    foreach ($f in $frames) { foreach ($z in $f.zones) { if (& $isResolve $z.name) { $rz.Add($f.first - $offset + [double]$z.start_ms * 1e6) } } }
    $rz.Sort()
    $nearest = { param($x) $a = 0; $b = $rz.Count - 1; while ($a -lt $b) { $mid = [int][math]::Floor(($a + $b) / 2); if ($rz[$mid] -lt $x) { $a = $mid + 1 } else { $b = $mid } }
      $best = $rz[$a]; if ($a -gt 0 -and [math]::Abs($rz[$a - 1] - $x) -lt [math]::Abs($best - $x)) { $best = $rz[$a - 1] }; return $x - $best }
    # Only what falls near a recorded frame is a check: a flight's warm-up frames between repeats
    # are drawn and labelled and never recorded (2 s a repeat on the desert, 2026-11-30), and a
    # resolve there would be held against a recorded frame's a pass or more away. Half the frame's
    # median span is the reach.
    $spanL = [Collections.Generic.List[double]]::new(); foreach ($f in $frames) { $spanL.Add($f.span) }; $spanL.Sort()
    $reach = (Get-Q $spanL 0.5) / 2
    $resL = [Collections.Generic.List[double]]::new(); $resR = [Collections.Generic.List[double]]::new(); $nL = 0; $nR = 0
    foreach ($lab in $labels) { if ($strings.ContainsKey($lab[2]) -and (& $isResolve $strings[$lab[2]]) -and $rz.Count) { $nL++; $x = (& $nearest ([double]$lab[0])) / 1e6; if ([math]::Abs($x) -le $reach) { $resL.Add($x) } } }
    foreach ($a in $runs) { if ($rz.Count) { $nR++; $x = (& $nearest ([double]$a - $shift)) / 1e6; if ([math]::Abs($x) -le $reach) { $resR.Add($x) } } }
    $resL.Sort(); $resR.Sort()
    $by = if ($resL.Count) { 'the labels'' resolve ranges' } else { 'the resolve''s runs of pixel warps' }
    $res = if ($resL.Count) { $resL } else { $resR }
    $med = Get-Q $res 0.5; $spread = (Get-Q $res 0.9) - (Get-Q $res 0.1)
    # Evidence enough to call the tie checked: at least one label or run within reach for every
    # second recorded frame (a recorded frame has one resolve, so a matched share under half is
    # the clocks apart by more than the reach, or a window holding few recorded frames).
    $floor = [math]::Max(1, [math]::Ceiling($frames.Count / 2))
    $checked = $res.Count -ge $floor
    "The read by starts: $($frames.Count) frames of the records fall in the capture's window ($withZones carry zones); the clocks tied by the session's start on the host's counter (systemClockNs $sessionClockNs)."
    if ($resL.Count) { "  the check, the labels: each resolve label's start less the nearest resolve zone's start, {0:F3} ms at the median ({1:F3} to {2:F3}; {3} of {4} labels within {5:F2} ms of a recorded resolve, the rest in frames the records do not hold)" -f (Get-Q $resL 0.5), (Get-Q $resL 0.1), (Get-Q $resL 0.9), $resL.Count, $nL, $reach }
    if ($resR.Count) { "  the check, the signal: each run of pixel warps' start (moved to where -SampleAt deals it) less the nearest resolve zone's start, {0:F3} ms at the median ({1:F3} to {2:F3}; {3} of {4} runs within {5:F2} ms of a recorded resolve)" -f (Get-Q $resR 0.5), (Get-Q $resR 0.1), (Get-Q $resR 0.9), $resR.Count, $nR, $reach }
    if (-not $checked) {
      $mode = "the tie is not checked: $($res.Count) resolve labels or runs of pixel warps fell within $('{0:F2}' -f $reach) ms of a recorded resolve, under the $floor (half the $($frames.Count) recorded frames) a check needs; the zones are dealt on the session clock alone, and every table below rests on that unchecked tie"
    } elseif ([math]::Abs($med) -gt $MaxSkewMs -or ([math]::Abs($med) -gt $TieToleranceMs -and $spread -gt $TieToleranceMs)) {
      Set-OccWhy "The read by starts refuses: the check finds the clocks $('{0:F3}' -f $med) ms apart by $by, spread $('{0:F3}' -f $spread) ms (10th to 90th), past -MaxSkewMs $MaxSkewMs or -TieToleranceMs $TieToleranceMs. The records' first marks and the capture are on one counter, so a skew this size means that premise failed, not that a shift is due."
      $script:occ.state = 'refused'; Stop-Phase 'tie'; Complete-Reduction
      exit 3
    } elseif ([math]::Abs($med) -gt $TieToleranceMs) {
      $offset = $offset - [long]($med * 1e6); $mode = "anchored: the clocks disagree by $('{0:F3}' -f $med) ms by $by, past -TieToleranceMs $TieToleranceMs; the zones are shifted by it"
    } else { $mode = "tied: the clocks agree within -TieToleranceMs $TieToleranceMs ms by $by ($($res.Count) of $($frames.Count) recorded frames matched, spread $('{0:F3}' -f $spread) ms)" }
    foreach ($f in $frames) {
      $b = $f.first - $offset; $fs.Add($b); $fe.Add($b + $f.span * 1e6)
      foreach ($z in $f.zones) { $s = $b + [double]$z.start_ms * 1e6; $zs.Add($s); $ze.Add($s + [double]$z.ms * 1e6); $zn.Add([string]$z.name) }
    }
  } else {
    # No tie: one frame's layout, the median of every zone's offset from the resolve's start by its
    # place in the frame, over the frames that have the modal count of zones, at every run.
    $counts = @{}; foreach ($f in $frames) { $counts[$f.zones.Count] = 1 + $counts[$f.zones.Count] }
    $modal = ($counts.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 1).Key
    $same = @($frames | Where-Object { $_.zones.Count -eq $modal -and @($_.zones | Where-Object { & $isResolve $_.name }).Count -gt 0 })
    if ($same.Count -eq 0 -or $runs.Count -eq 0) { Set-OccWhy "The read by starts: no clock tie (session clock $sessionClockNs, $uncal of $withZones records with no first mark) and no layout to anchor ($($same.Count) frames with a resolve zone, $($runs.Count) runs): nothing dealt."; return }
    $tmpl = for ($k = 0; $k -lt $modal; $k++) {
      # The median start and the median end, not the median length (R408): a zone inside another in
      # every frame starts no earlier and ends no later than it at the median too, so the layout
      # keeps the nesting, where a median start plus a median length can end past the holder.
      $off = [Collections.Generic.List[double]]::new(); $end = [Collections.Generic.List[double]]::new()
      foreach ($f in $same) { $r0 = [double](@($f.zones | Where-Object { & $isResolve $_.name })[0].start_ms); $o = [double]$f.zones[$k].start_ms - $r0; $off.Add($o); $end.Add($o + [double]$f.zones[$k].ms) }
      $off.Sort(); $end.Sort(); $o = Get-Q $off 0.5; [pscustomobject]@{ name = [string]$same[0].zones[$k].name; off = $o; ms = (Get-Q $end 0.5) - $o }
    }
    $spanL = [Collections.Generic.List[double]]::new(); foreach ($f in $same) { $spanL.Add($f.span) }; $spanL.Sort(); $spanM = Get-Q $spanL 0.5
    $first = ($tmpl | Measure-Object off -Minimum).Minimum
    $mode = "anchored on the resolve's runs: no clock tie (session clock $sessionClockNs, $uncal of $withZones records with no first mark), so one frame's layout ($modal zones, the median offsets from the resolve's start over $($same.Count) frames) is placed at each of $($runs.Count) runs"
    "The read by starts: $mode."
    $prevEnd = [double]::MinValue
    foreach ($a in $runs) {
      $r0 = [double]$a - $shift
      $b = $r0 + $first * 1e6; if ($b -lt $prevEnd) { $b = $prevEnd }
      $fs.Add($b); $fe.Add([math]::Max($b, $r0 + ($first * 1e6) + $spanM * 1e6)); $prevEnd = $fe[$fe.Count - 1]
      foreach ($z in $tmpl) { $s = $r0 + $z.off * 1e6; $zs.Add($s); $ze.Add($s + $z.ms * 1e6); $zn.Add($z.name) }
    }
  }
  if ($tied) { "  $mode" }
  # Deal: the zones in start order, every instant (its middle) to the zone that holds it.
  $zo = [int[]](0..($zs.Count - 1)); $zk = $zs.ToArray(); [Array]::Sort($zk, $zo)
  # [Array]::Sort is not stable: a run of zones with one start goes back to the records' order, in
  # which a nested zone comes after the zone round it (the timer lists it so), R408.
  for ($a = 0; $a -lt $zk.Length; ) { $b = $a + 1; while ($b -lt $zk.Length -and $zk[$b] -eq $zk[$a]) { $b++ }; if ($b - $a -gt 1) { [Array]::Sort($zo, $a, $b - $a) }; $a = $b }
  # The nesting (R408): a zone wholly inside an earlier one is nested in it (R406: each class's draw
  # inside the resolve's), one deeper, and its length is taken from the holder's own milliseconds,
  # so a row's milliseconds and its instants describe the same stretch of the frame and the column
  # sums to the zones' frame once. A class zone that carries its resolve's own two stamps is inside
  # it by the records' order above. Zones of two frames are never wholly one inside the other.
  $zd = [int[]]::new($zs.Count); $inner = [double[]]::new($zs.Count); $stack = [Collections.Generic.List[int]]::new(); $nests = 0
  foreach ($c in $zo) {
    while ($stack.Count -and $ze[$c] -gt $ze[$stack[$stack.Count - 1]]) { $stack.RemoveAt($stack.Count - 1) }
    if ($stack.Count) { $p = $stack[$stack.Count - 1]; $zd[$c] = $zd[$p] + 1; $inner[$p] += $ze[$c] - $zs[$c]; $nests++ }
    $stack.Add($c)
  }
  $acc = @{}; $zi = 0; $fi = 0; $dealt = @{}   # row -> the zone it was dealt to (the labels' cross-table)
  $winFrames = @{}; $zoneMs = @{}
  for ($k = 0; $k -lt $rows.Count; $k++) {
    if ($times[$k] -lt $tLo -or $times[$k] -gt $tHi) { continue }
    $h = [double]$times[$k] - $shift
    while ($zi -lt $zo.Length -and $ze[$zo[$zi]] -le $h) { $zi++ }
    $name = $null
    # Zones of one frame do not overlap but where one holds others (R406: each class's draw inside
    # the resolve's zone), and then the instant goes to the innermost that holds it, the deepest by
    # the nesting above (R408: by depth, not by the nearer end, which two zones with the same stamps
    # tie on); a later zone can start before an earlier one ends otherwise only across frames, so
    # look at the next few.
    $held = -1
    for ($q = $zi; $q -lt [math]::Min($zo.Length, $zi + 12); $q++) {
      $c = $zo[$q]
      if ($zs[$c] -gt $h) { break }
      if ($h -lt $ze[$c] -and ($held -lt 0 -or $zd[$c] -gt $zd[$held] -or ($zd[$c] -eq $zd[$held] -and $ze[$c] -le $ze[$held]))) { $held = $c }
    }
    if ($held -ge 0) { $name = $zn[$held] }
    if (-not $name) {
      while ($fi -lt $fs.Count -and $fe[$fi] -le $h) { $fi++ }
      $name = if ($fi -lt $fs.Count -and $fs[$fi] -le $h) { '(between zones)' } else { '(between frames)' }
    }
    if (-not $acc.ContainsKey($name)) { $acc[$name] = [Collections.Generic.List[double[]]]::new() }
    $acc[$name].Add($rows[$k]); $dealt[$k] = $name
  }
  Stop-Phase 'deal'
  # Milliseconds a frame by zone, over the frames and zones whose middle falls inside the read window
  # (its first instant stands for the period before it).
  $nWin = 0; $spanSum = 0.0; $wLo = $tLo - $period
  for ($q = 0; $q -lt $fs.Count; $q++) { $mid = ($fs[$q] + $fe[$q]) / 2; if ($mid -ge $wLo -and $mid -le $tHi) { $nWin++; $spanSum += ($fe[$q] - $fs[$q]) / 1e6 } }
  # A zone's own: its length less the zones inside it (R408), as its instants are.
  for ($q = 0; $q -lt $zs.Count; $q++) { $mid = ($zs[$q] + $ze[$q]) / 2; if ($mid -ge $wLo -and $mid -le $tHi) { $zoneMs[$zn[$q]] = $zoneMs[$zn[$q]] + ($ze[$q] - $zs[$q] - $inner[$q]) / 1e6 } }
  $nWin = [math]::Max(1, $nWin); $spanMean = $spanSum / $nWin
  # Get-Q's rank over the column sorted in C# (T287: the PowerShell loop here was half the read by starts).
  $pick = { param($rs, $c, $p) if ($c -lt 0) { return [double]::NaN }; $l = [EngineNsys.ExportReader]::Sorted($rs, $c); if ($l.Length -eq 0) { return [double]::NaN }; return $l[[int][math]::Floor($p * ($l.Length - 1))] }
  $fq = { param($rs, $c) $m = & $pick $rs $c 0.5; if ([double]::IsNaN($m)) { 'n/a' } else { '{0:F0} ({1:F0}-{2:F0})' -f $m, (& $pick $rs $c 0.1), (& $pick $rs $c 0.9) } }
  $fm = { param($rs, $c) $m = & $pick $rs $c 0.5; if ([double]::IsNaN($m)) { 'n/a' } else { '{0:F0}' -f $m } }
  $total = 0; foreach ($v in $acc.Values) { $total += $v.Count }
  "  $total instants dealt over $nWin frames (the frame $('{0:F2}' -f $spanMean) ms on the card at the mean; an instant dealt at -SampleAt $SampleAt, $('{0:+0.000;-0.000}' -f (- $shift / 1e6)) ms from its timestamp)"
  ''
  $unchecked = if ($tied -and -not $checked) { 'ON AN UNCHECKED TIE: ' } else { '' }
  $unchecked + 'By zone (every zone of at least 0.05 ms a frame; every figure a share of its peak, %: the median, then the 10th to 90th percentile; warps in flight is the three kinds summed):'
  ''
  'zone | ms a frame | share of the frame | instants | SM issue | warps in flight | pixel | compute | vtg | SMs active | DRAM read | DRAM write'
  '---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:'
  $names = @($zoneMs.Keys | Where-Object { $zoneMs[$_] / $nWin -ge 0.05 } | Sort-Object { - $zoneMs[$_] }) + @('(between zones)', '(between frames)')
  $script:occ.state = 'dealt'; $script:occ.tie = $mode; $script:occ.tie_checked = [bool]($tied -and $checked)
  $script:occ.frames = $nWin; $script:occ.instants = $total; $script:occ.frame_ms = [math]::Round($spanMean, 3)
  $num = { param($v, [int]$d) if ([double]::IsNaN($v)) { $null } else { [math]::Round($v, $d) } }
  $pct = { param($rs, $c) [ordered]@{ p50 = (& $num (& $pick $rs $c 0.5) 1); p10 = (& $num (& $pick $rs $c 0.1) 1); p90 = (& $num (& $pick $rs $c 0.9) 1) } }
  # The share of the zone's instruction requests to the GCC that missed it, %: misses over requests,
  # each summed over the instants that hold both (one peak for both, so the sums' ratio is the count's).
  $missShare = { param($rs) if (-not $instPair.Count) { return [double]::NaN }; $q = $instPair[0][0]; $m = $instPair[0][1]; $sq = 0.0; $sm = 0.0
    foreach ($r in $rs) { if (-not [double]::IsNaN($r[$q]) -and -not [double]::IsNaN($r[$m])) { $sq += $r[$q]; $sm += $r[$m] } }
    if ($sq -gt 0) { 100.0 * $sm / $sq } else { [double]::NaN } }
  $zoneRows = [Collections.Generic.List[object]]::new()
  foreach ($n in $names) {
    $rs = if ($acc.ContainsKey($n)) { , $acc[$n] } else { , [Collections.Generic.List[double[]]]::new() }
    $perFrame = if ($zoneMs.ContainsKey($n)) { '{0:F2}' -f ($zoneMs[$n] / $nWin) } else { '' }
    $share = if ($zoneMs.ContainsKey($n)) { '{0:F1}%' -f (100 * $zoneMs[$n] / $nWin / [math]::Max(1e-9, $spanMean)) } else { '{0:F1}%' -f (100 * $rs.Count / [math]::Max(1, $total)) }
    $zoneRows.Add([ordered]@{ zone = $n; ms = $(if ($zoneMs.ContainsKey($n)) { [math]::Round($zoneMs[$n] / $nWin, 3) } else { $null })
      share_pct = [double]$share.TrimEnd('%'); instants = $rs.Count; issue = (& $pct $rs $col.issue); warps = (& $pct $rs $warpCol)
      pixel = (& $num (& $pick $rs $col.pixel 0.5) 1); compute = (& $num (& $pick $rs $col.compute 0.5) 1); vtg = (& $num (& $pick $rs $col.vtg 0.5) 1)
      sms_active = (& $num (& $pick $rs $col.active 0.5) 1); dram_read = (& $num (& $pick $rs $col.dread 0.5) 1); dram_write = (& $num (& $pick $rs $col.dwrite 0.5) 1) })
    # The memory columns where the set has them (T267): the median, by the set's own names.
    if ($memFound) { $mm = [ordered]@{}; foreach ($k in $mem.Keys) { $mm[$k] = & $num (& $pick $rs $mem[$k] 0.5) 1 }; $zoneRows[$zoneRows.Count - 1].memory = $mm }
    # The instruction traffic where the export has it (T341): the medians, and the miss share an added field.
    if ($instFound) { $im = [ordered]@{}; foreach ($k in $inst.Keys) { $im[$k] = & $num (& $pick $rs $inst[$k] 0.5) 1 }; $im['inst miss share'] = & $num (& $missShare $rs) 1; $zoneRows[$zoneRows.Count - 1].inst = $im }
    '{0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} | {9} | {10} | {11}' -f $n, $perFrame, $share, $rs.Count, (& $fq $rs $col.issue), (& $fq $rs $warpCol),
      (& $fm $rs $col.pixel), (& $fm $rs $col.compute), (& $fm $rs $col.vtg), (& $fm $rs $col.active), (& $fm $rs $col.dread), (& $fm $rs $col.dwrite)
  }
  $script:occ.zones = $zoneRows.ToArray()
  if ($memFound) {
    ''
    $unchecked + "Memory by zone ($setName; the same zones; the median, as the set gives it: the L1's stages and the RT core a share of their peak, the L2's hit rates a ratio, the pixel registers a share of the register file, %):"
    ''
    'zone | ' + (@($mem.Keys) -join ' | ')
    '---|' + ((@($mem.Keys) | ForEach-Object { '---:' }) -join '|')
    foreach ($n in $names) {
      $rs = if ($acc.ContainsKey($n)) { , $acc[$n] } else { , [Collections.Generic.List[double[]]]::new() }
      $n + ' | ' + ((@($mem.Keys) | ForEach-Object { & $fm $rs $mem[$_] }) -join ' | ')
    }
  }
  if ($instFound) {
    ''
    $unchecked + "Instruction traffic by zone ($setName; the same zones; the median, as the set gives it: requests from the SMs' instruction caches to the GCC and the ones that missed it there too, a share of the GCC's instruction throughput and GB/s as exported, the GCC's constant hit rate a ratio, %; the miss share is misses over requests summed over the zone's instants, % - a share of the GCC's traffic, not a hit rate of the SM's own cache):"
    ''
    'zone | ' + (@($inst.Keys) -join ' | ') + ' | inst miss share'
    '---|' + ((@($inst.Keys) | ForEach-Object { '---:' }) -join '|') + '|---:'
    foreach ($n in $names) {
      $rs = if ($acc.ContainsKey($n)) { , $acc[$n] } else { , [Collections.Generic.List[double[]]]::new() }
      $sh = & $missShare $rs
      $n + ' | ' + ((@($inst.Keys) | ForEach-Object { if ($_ -like '*GB/s') { $m = & $pick $rs $inst[$_] 0.5; if ([double]::IsNaN($m)) { 'n/a' } else { [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:G4}', $m) } } else { & $fm $rs $inst[$_] } }) -join ' | ') + ' | ' + $(if ([double]::IsNaN($sh)) { 'n/a' } else { [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:F1}', $sh) })
    }
  }
  # What else the counters part, for the zones of at least 0.2 ms: every other rate the set samples.
  $main = @($col.Values) + $computeSrc + @($mem.Values) + @($inst.Values)
  $others = @($metricName.GetEnumerator() | Where-Object { $_.Key -notin $main -and $_.Value -match '\[(Throughput %|GB/s|MHz)\]$' } | Sort-Object Key)
  if ($others.Count) {
    ''
    'What else the counters part (zones of at least 0.2 ms a frame; the median):'
    ''
    'zone | ' + (($others | ForEach-Object { $_.Value }) -join ' | ')
    '---|' + (($others | ForEach-Object { '---:' }) -join '|')
    foreach ($n in $names) {
      if ($zoneMs.ContainsKey($n) -and $zoneMs[$n] / $nWin -lt 0.2) { continue }
      $rs = if ($acc.ContainsKey($n)) { , $acc[$n] } else { , [Collections.Generic.List[double[]]]::new() }
      $n + ' | ' + (($others | ForEach-Object { $m = & $pick $rs $_.Key 0.5; if ([double]::IsNaN($m)) { 'n/a' } else { '{0:G4}' -f $m } }) -join ' | ')
    }
  }
  Stop-Phase 'zone tables'
  # Held against the labels where a label is named as a zone: the same instants' figures by the two
  # joins (the labels' by timestamp, [start, end), as the label join below reads them).
  if ($labels.Count) {
    $lab = @{}; $labMs = @{}
    # Inside a recorded frame only, for both joins: the warm-up frames between a flight's repeats are
    # labelled and never recorded, and their ranges would be counted against no zone.
    $fsA = $fs.ToArray(); $feA = $fe.ToArray()
    $inFrame = { param([double]$x) $a = 0; $b = $fsA.Length - 1; if ($b -lt 0 -or $x -lt $fsA[0]) { return $false }
      while ($a -lt $b) { $m = [int][math]::Ceiling(($a + $b) / 2); if ($fsA[$m] -le $x) { $a = $m } else { $b = $m - 1 } }; return $x -lt $feA[$a] }
    $lr = @($labels | ForEach-Object { [pscustomobject]@{ s = [double]$_[0]; e = [double]$_[1]; n = $(if ($strings.ContainsKey($_[2])) { $strings[$_[2]] } else { '' }) } } | Where-Object { $_.s -ge $tLo -and $_.s -le $tHi -and (& $inFrame $_.s) } | Sort-Object s)
    foreach ($x in $lr) { $labMs[$x.n] = $labMs[$x.n] + ($x.e - $x.s) / 1e6 }
    $li = 0; $open = [Collections.Generic.List[object]]::new(); $cross = @{}
    for ($k = 0; $k -lt $rows.Count; $k++) {
      $t = [double]$times[$k]; if ($t -lt $tLo -or $t -gt $tHi -or -not (& $inFrame ($t - $shift))) { continue }; $t = $t - $shift   # where the zones' join deals it
      while ($li -lt $lr.Count -and $lr[$li].s -le $t) { $open.Add($lr[$li]); $li++ }
      for ($q = $open.Count - 1; $q -ge 0; $q--) { if ($open[$q].e -le $t) { $open.RemoveAt($q) } }
      # Each open label's name once (a set, not `Select-Object -Unique`: a pipeline an instant was a
      # third of this join, T287; both case-sensitive, first seen first).
      $uniq = [Collections.Generic.List[string]]::new(); $seenN = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
      foreach ($x in $open) { if ($seenN.Add([string]$x.n)) { $uniq.Add([string]$x.n) } }
      foreach ($n in $uniq) {
        if (-not $lab.ContainsKey($n)) { $lab[$n] = [Collections.Generic.List[double[]]]::new(); $cross[$n] = @{} }
        $lab[$n].Add($rows[$k]); $z = if ($dealt.ContainsKey($k)) { $dealt[$k] } else { '(not dealt)' }; $cross[$n][$z] = 1 + $cross[$n][$z]
      }
    }
    ''
    $unchecked + 'By starts against the labels, where a label is named as a zone, inside the frames the records hold (ms a frame, instants, SM issue and warps in flight at the median; the difference as a fraction of the labels'' figure):'
    ''
    'pass | ms: labels / starts | instants: labels / starts | SM issue: labels / starts | warps in flight: labels / starts | the largest difference'
    '---|---:|---:|---:|---:|---:'
    $fracs = @()
    foreach ($n in @($labMs.Keys | Where-Object { $zoneMs.ContainsKey($_) } | Sort-Object { - $labMs[$_] })) {
      $a = if ($lab.ContainsKey($n)) { , $lab[$n] } else { , [Collections.Generic.List[double[]]]::new() }
      $b = if ($acc.ContainsKey($n)) { , $acc[$n] } else { , [Collections.Generic.List[double[]]]::new() }
      $m1 = $labMs[$n] / $nWin; $m2 = $zoneMs[$n] / $nWin
      $i1 = & $pick $a $col.issue 0.5; $i2 = & $pick $b $col.issue 0.5; $w1 = & $pick $a $warpCol 0.5; $w2 = & $pick $b $warpCol 0.5
      # (Each term in its own parentheses: a comma binds tighter than a division.)
      $d = @(([math]::Abs($m2 - $m1) / [math]::Max(1e-9, $m1)), ([math]::Abs($b.Count - $a.Count) / [math]::Max(1, $a.Count)), ([math]::Abs($i2 - $i1) / [math]::Max(1e-9, $i1)), ([math]::Abs($w2 - $w1) / [math]::Max(1e-9, $w1))) | Where-Object { -not [double]::IsNaN($_) } | Measure-Object -Maximum
      $mx = if ($d.Count) { $d.Maximum } else { [double]::NaN }
      if ($m1 -ge 0.1) { $fracs += $mx }
      '{0} | {1:F3} / {2:F3} | {3} / {4} | {5:F0} / {6:F0} | {7:F0} / {8:F0} | {9:F1}%' -f $n, $m1, $m2, $a.Count, $b.Count, $i1, $i2, $w1, $w2, (100 * $mx)
    }
    "  (a pass whose labels read under a tenth of a millisecond is listed and not counted in the agreement: those are the ranges Nsight ends at once)"
    if ($nests -gt 0) { "  (by starts a zone with zones inside it reads its own milliseconds and instants, its length less theirs, where its label holds them all: $nests zones of the frames read are nested)" }
    # Where each label's instants went by starts (S4 of the R285 review): a label whose instants the
    # zones give to a neighbour is a label and a zone that do not cover the same work.
    ''
    'Where each label''s instants were dealt by starts (label: zone instants, the most first):'
    ''
    foreach ($n in @($cross.Keys | Sort-Object { - $lab[$_].Count })) {
      '  ' + $n + ': ' + ((@($cross[$n].GetEnumerator() | Sort-Object Value -Descending) | ForEach-Object { '{0} {1}' -f $_.Key, $_.Value }) -join ', ')
    }
    Stop-Phase 'labels by starts'
  }
}
Invoke-ByStarts
Save-Occupancy

# The engine's frame records of the same flight, the summary line (percentiles, no `frame`) skipped.
# With accumulation on a record's times are under `reconstructed` (ADR-0064), and read from there.
# The zones are cut from each line before it is parsed (R289): no figure here is theirs, and what
# the parser is given is then the line a flight with `renderer.frame.zones` off writes, so every
# frame of a long flight costs the same to read either way (`gpu-pass-metrics.Tests.ps1 -ReadTime`).
function Read-FrameRecords([string]$file) {
  $recs = [Collections.Generic.List[object]]::new()
  if (-not (Test-Path $file)) { return , $recs }
  foreach ($l in [IO.File]::ReadLines($file)) {
    $j = [EngineNsys.FrameLine]::WithoutZones($l) | ConvertFrom-Json -Depth 8
    if ($null -eq $j.PSObject.Properties['frame']) { continue }
    $g = if ($j.reconstructed -and $j.reconstructed.gpu_ms) { $j.reconstructed.gpu_ms } else { $j.gpu_ms }
    if ($g) { $recs.Add([pscustomobject]@{ gpu = $g; frame = $j.gpu_frame }) }
  }
  return , $recs
}

if ($labelFree) {
  # ---- the label-free read (R219 stage 2) ----
  # Without labels a sampling instant cannot be given to a pass, but it can be given to the kind
  # of shader that was running: the GB20x general set samples warps in flight separately for
  # vertex/tess/geometry, pixel and compute warps. In the flown frame the raster passes (the
  # resolve, its classify draw, the accumulation's encode, and under `--raster hw` the visibility
  # raster) run pixel warps and everything else compute warps, so the split by kind is a split
  # between those two groups of passes, with no join and no clock.
  $period = 0.0
  # SM issue and the three warp kinds (the pixel and compute warps class an instant, and all three
  # are its warps in flight); the rest reads n/a where the set has none (the top-level set has no SMs
  # active, T267).
  foreach ($k in 'issue', 'vtg', 'pixel') { if ($col[$k] -lt 0) { "the export has no metric for '$k' in the set's names; the read needs SM issue and the three warp kinds"; exit 3 } }
  if (-not $computeSrc.Count) { "the export has no metric for 'compute' in the set's names (every queue the set names); the read needs SM issue and the three warp kinds"; exit 3 }
  $slot = @{}; $slot[$col.issue] = 1; if ($col.vtg -ge 0) { $slot[$col.vtg] = 2 }; $slot[$col.pixel] = 3; foreach ($c in $computeSrc) { $slot[$c] = 4 }
  foreach ($p in @(@('active', 5), @('dread', 6), @('dwrite', 7))) { if ($col[$p[0]] -ge 0) { $slot[$col[$p[0]]] = $p[1] } }
  # One row an instant: [time ns, issue, vtg, pixel, compute, active, dram read, dram write, warps summed]
  $order = [int[]](0..($ts.Count - 1)); $keys = $ts.ToArray(); [Array]::Sort($keys, $order)
  $inst = [Collections.Generic.List[double[]]]::new()
  $i = 0
  while ($i -lt $order.Length) {
    $t = $keys[$i]; $row = [double[]]::new(9); for ($c = 1; $c -lt 9; $c++) { $row[$c] = [double]::NaN }; $row[0] = $t
    # A slot several metrics feed (the top-level set's two compute queues) holds their sum.
    while ($i -lt $order.Length -and $keys[$i] -eq $t) { $m = $ms[$order[$i]]; if ($slot.ContainsKey($m)) { $sl = $slot[$m]; $row[$sl] = $(if ([double]::IsNaN($row[$sl])) { $vs[$order[$i]] } else { $row[$sl] + $vs[$order[$i]] }) }; $i++ }
    $row[8] = 0.0; foreach ($c in 2, 3, 4) { if (-not [double]::IsNaN($row[$c])) { $row[8] += $row[$c] } }
    $inst.Add($row)
  }
  # -FromS / -ToS: read only part of the capture (seconds from its first instant), to leave out a
  # pause the flight made inside the window (a repeat's warm-up, a hitch) that is not its frames.
  if ($FromS -gt 0 -or $ToS -gt 0) {
    $t0 = $inst[0][0]; $kept = [Collections.Generic.List[double[]]]::new()
    foreach ($r in $inst) { $s = ($r[0] - $t0) / 1e9; if ($s -ge $FromS -and ($ToS -le 0 -or $s -lt $ToS)) { $kept.Add($r) } }
    "read from $FromS s to $(if ($ToS -gt 0) { "$ToS s" } else { 'the end' }) of the capture: $($kept.Count) of $($inst.Count) instants"
    $inst = $kept
  }
  $dts = [Collections.Generic.List[double]]::new(); for ($k = 1; $k -lt $inst.Count; $k++) { $dts.Add($inst[$k][0] - $inst[$k - 1][0]) }
  $dts.Sort(); $period = if ($dts.Count) { $dts[[int][math]::Floor(($dts.Count - 1) / 2)] } else { 0.0 }
  $spanS = if ($inst.Count -gt 1) { ($inst[$inst.Count - 1][0] - $inst[0][0]) / 1e9 } else { 0 }
  "metrics only (no Vulkan trace, no labels): $($inst.Count) sampling instants over {0:F2} s, one every {1:F1} us; $($metricIndex.Count) metrics" -f $spanS, ($period / 1e3)
  "a kind of warp is in flight at an instant when its share of the SMs' warp slots is at least $KindThreshold % (the set gives whole percents; the desktop alone, the card otherwise idle, reads 0 or 1 % pixel warps at its 90th percentile, 2026-11-30)"

  function Get-Quantiles($rows, [int]$c) {
    $l = [Collections.Generic.List[double]]::new($rows.Count)
    foreach ($r in $rows) { if (-not [double]::IsNaN($r[$c])) { $l.Add($r[$c]) } }
    if ($l.Count -eq 0) { return @([double]::NaN, [double]::NaN, [double]::NaN) }
    $l.Sort(); $n = $l.Count - 1
    return @($l[[int][math]::Floor(0.1 * $n)], $l[[int][math]::Floor(0.5 * $n)], $l[[int][math]::Floor(0.9 * $n)])
  }
  function Format-Q($v) { if ([double]::IsNaN($v[1])) { 'n/a' } else { '{0:F0} ({1:F0}-{2:F0})' -f $v[1], $v[0], $v[2] } }
  function Format-M($v) { if ([double]::IsNaN($v[1])) { 'n/a' } else { '{0:F0}' -f $v[1] } }
  function Get-Kind($r) {
    $k = @(); if ($r[2] -ge $KindThreshold) { $k += 'vtg' }; if ($r[3] -ge $KindThreshold) { $k += 'pixel' }; if ($r[4] -ge $KindThreshold) { $k += 'compute' }
    if ($k.Count) { return ($k -join '+') } else { return 'neither' }
  }
  $byKind = [ordered]@{}
  foreach ($r in $inst) { $k = Get-Kind $r; if (-not $byKind.Contains($k)) { $byKind[$k] = [Collections.Generic.List[double[]]]::new() }; $byKind[$k].Add($r) }
  ''
  'The split by warp kind (every figure a share of its peak, %: median, then 10th to 90th percentile; warps in flight is the three kinds summed, a share of the SMs'' warp slots):'
  ''
  'kind in flight | instants | share | SM issue | warps in flight | pixel | compute | vtg | SMs active | DRAM read | DRAM write'
  '---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:'
  $kindOrder = @('pixel', 'compute', 'pixel+compute', 'vtg+pixel', 'vtg', 'vtg+compute', 'vtg+pixel+compute', 'neither')
  $sets = @($kindOrder | Where-Object { $byKind.Contains($_) }) + @($byKind.Keys | Where-Object { $_ -notin $kindOrder })
  foreach ($k in $sets + @('(all)')) {
    # (The unary comma keeps a kind of one instant a list: an `if` enumerates what it returns.)
    $rows = if ($k -eq '(all)') { , $inst } else { , $byKind[$k] }
    '{0} | {1} | {2:F1}% | {3} | {4} | {5} | {6} | {7} | {8} | {9} | {10}' -f $k, $rows.Count, (100 * $rows.Count / [math]::Max(1, $inst.Count)),
      (Format-Q (Get-Quantiles $rows 1)), (Format-Q (Get-Quantiles $rows 8)), (Format-Q (Get-Quantiles $rows 3)), (Format-Q (Get-Quantiles $rows 4)),
      (Format-M (Get-Quantiles $rows 2)), (Format-Q (Get-Quantiles $rows 5)), (Format-Q (Get-Quantiles $rows 6)), (Format-Q (Get-Quantiles $rows 7))
  }

  # ---- the fold over the frame, anchored on the signal ----
  # Records before FrameGpu version 3 carry every pass's duration (`gpu_ms`) and the frame's span,
  # but no time a pass or a frame began on any clock, so they cannot place a sample in a frame (the
  # read by starts, above, does it for version 3). The signal can: the resolve is the frame's one long run of pixel warps, so a run of pixel
  # instants at least -MinRunMs long (a gap of one instant allowed) is taken as a frame's resolve,
  # and every instant is folded by its time since the latest such run began.
  # An instant with vertex/tess/geometry warps as well is the visibility raster's (`--raster hw`:
  # mesh shaders and their fragments), never the resolve's, and does not extend or start a run
  # (2026-11-30: counted, it made every hw frame two runs and the fold's check failed by 30 %).
  $runs = [Collections.Generic.List[double[]]]::new()   # [start ns, end ns]
  $start = -1.0; $last = -1.0
  foreach ($r in $inst) {
    if ($r[3] -ge $KindThreshold -and -not ($r[2] -ge $KindThreshold)) {
      if ($start -ge 0 -and ($r[0] - $last) -le 2.5 * $period) { $last = $r[0] }
      else { if ($start -ge 0) { $runs.Add(@($start, ($last + $period))) }; $start = $r[0]; $last = $r[0] }
    }
  }
  if ($start -ge 0) { $runs.Add(@($start, ($last + $period))) }
  $anchors = [Collections.Generic.List[double[]]]::new()
  foreach ($run in $runs) { if (($run[1] - $run[0]) / 1e6 -ge $MinRunMs) { $anchors.Add($run) } }
  ''
  "The fold over the frame, anchored on the signal: $($runs.Count) runs of pixel-warp instants with no vtg warps, $($anchors.Count) of them at least $MinRunMs ms (taken as a frame's resolve)"
  if ($anchors.Count -ge 3) {
    $len = [Collections.Generic.List[double]]::new(); $gap = [Collections.Generic.List[double]]::new()
    for ($k = 0; $k -lt $anchors.Count; $k++) {
      $len.Add(($anchors[$k][1] - $anchors[$k][0]) / 1e6)
      if ($k -gt 0) { $gap.Add(($anchors[$k][0] - $anchors[$k - 1][0]) / 1e6) }
    }
    $len.Sort(); $gap.Sort()
    $qq = { param($l, $p) $l[[int][math]::Floor($p * ($l.Count - 1))] }
    $runMs = & $qq $len 0.5; $periodMs = & $qq $gap 0.5
    "  the run (the resolve, by the signal): {0:F2} ms at the median ({1:F2}-{2:F2}); from one run's start to the next: {3:F2} ms ({4:F2}-{5:F2})" -f $runMs, (& $qq $len 0.1), (& $qq $len 0.9), $periodMs, (& $qq $gap 0.1), (& $qq $gap 0.9)
    $recs = Read-FrameRecords (Join-Path $Out 'frames.jsonl')
    if ($recs.Count) {
      $med = { param($vals) $a = @($vals | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_ } | Sort-Object); if ($a.Count) { $a[[int][math]::Floor(($a.Count - 1) / 2)] } else { [double]::NaN } }
      $raster = & $med ($recs | ForEach-Object { [double]$_.gpu.resolve + [double]$_.gpu.resolve_classify })
      $hwMs = & $med ($recs | ForEach-Object { [double]$_.gpu.hw })
      $frameP = & $med ($recs | Where-Object { $_.frame } | ForEach-Object { [double]$_.frame.span_ms + [double]$_.frame.idle_ms })
      $spanM = & $med ($recs | Where-Object { $_.frame } | ForEach-Object { [double]$_.frame.span_ms })
      "  the records ($($recs.Count) frames of the flight): the resolve's buckets (resolve + resolve_classify) {0:F2} ms at the median; the frame on the card (gpu_frame span + idle) {1:F2} ms, its span {2:F2}; the visibility raster (hw, vtg and pixel warps, never an anchor) {3:F2}" -f $raster, $frameP, $spanM, $hwMs
      "  the check: run against the resolve's buckets {0:+0.00;-0.00} ms ({1:F0}%), run-to-run against the frame {2:+0.00;-0.00} ms ({3:F0}%)" -f ($runMs - $raster), (100 * ($runMs - $raster) / [math]::Max(1e-9, $raster)), ($periodMs - $frameP), (100 * ($periodMs - $frameP) / [math]::Max(1e-9, $frameP))
      ''
      "The records' buckets at the median (ms a frame; the GPU's own timer, every bucket over 0.05):"
      $bucketNames = @($recs[0].gpu.PSObject.Properties | Where-Object { $_.Value -is [ValueType] } | ForEach-Object Name)
      $line = foreach ($n in $bucketNames) { $m = & $med ($recs | ForEach-Object { $_.gpu.$n }); if ($m -gt 0.05) { [pscustomobject]@{ n = $n; m = $m } } }
      '  ' + ((@($line) | Sort-Object m -Descending | ForEach-Object { '{0} {1:F2}' -f $_.n, $_.m }) -join ', ')
    }
    # Fold: 1 ms bins from the latest anchor's start, up to the 90th percentile of the period.
    $binMs = 1.0; $nBins = [int][math]::Ceiling((& $qq $gap 0.9) / $binMs)
    $bins = @(for ($b = 0; $b -lt $nBins; $b++) { , [Collections.Generic.List[double[]]]::new() })
    $ai = 0
    foreach ($r in $inst) {
      while ($ai + 1 -lt $anchors.Count -and $anchors[$ai + 1][0] -le $r[0]) { $ai++ }
      if ($anchors[$ai][0] -gt $r[0]) { continue }
      $ph = ($r[0] - $anchors[$ai][0]) / 1e6
      $b = [int][math]::Floor($ph / $binMs); if ($b -lt $nBins) { $bins[$b].Add($r) }
    }
    ''
    'ms after the run began | instants | SM issue | warps in flight | pixel | compute | vtg | SMs active | DRAM read | nothing in flight'
    '---:|---:|---:|---:|---:|---:|---:|---:|---:|---:'
    for ($b = 0; $b -lt $nBins; $b++) {
      if ($bins[$b].Count -eq 0) { continue }
      $idle = 0; foreach ($r in $bins[$b]) { if ((Get-Kind $r) -eq 'neither') { $idle++ } }
      '{0:F0}-{1:F0} | {2} | {3} | {4} | {5} | {6} | {7} | {8} | {9} | {10:F0}%' -f ($b * $binMs), (($b + 1) * $binMs), $bins[$b].Count,
        (Format-Q (Get-Quantiles $bins[$b] 1)), (Format-Q (Get-Quantiles $bins[$b] 8)), (Format-M (Get-Quantiles $bins[$b] 3)),
        (Format-M (Get-Quantiles $bins[$b] 4)), (Format-M (Get-Quantiles $bins[$b] 2)), (Format-M (Get-Quantiles $bins[$b] 5)), (Format-M (Get-Quantiles $bins[$b] 6)),
        (100 * $idle / $bins[$b].Count)
    }
  }
  else { '  too few runs to fold (fewer than three): no frame shape in the signal at this threshold' }

  # The card's own once-a-second figures over the captured window (record -MetricsOnly writes
  # dmon.txt; the window is the session's start, to the second, plus the samples' own times).
  $dmonFile = Join-Path $Out 'dmon.txt'
  if ((Test-Path $dmonFile) -and $sessionStart) {
    $w0 = $sessionStart.AddMilliseconds($inst[0][0] / 1e6); $w1 = $sessionStart.AddMilliseconds($inst[$inst.Count - 1][0] / 1e6)
    # Inside the window, and over the flight's other busy seconds (sm at least 50) for comparison:
    # sampling the counters at 2 kHz is not free (2026-11-30: the forest's frames drew about 55 W
    # more inside the window than the same frames after it).
    $sets = @{}; foreach ($w in 'in', 'out') { $sets[$w] = @{ pwr = [Collections.Generic.List[double]]::new(); sm = [Collections.Generic.List[double]]::new(); mem = [Collections.Generic.List[double]]::new(); pclk = [Collections.Generic.List[double]]::new() } }
    $head = $null
    foreach ($l in [IO.File]::ReadLines($dmonFile)) {
      $f = ($l.Trim() -replace '^#\s*', '') -split '\s+'
      if ($l.StartsWith('#')) { if (-not $head -and $f -contains 'pwr') { $head = $f }; continue }
      if (-not $head -or $f.Count -lt $head.Count) { continue }
      $at = [datetime]::ParseExact($f[0] + ' ' + $f[1], 'yyyyMMdd HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture)
      $get = { param($n) $x = [array]::IndexOf($head, $n); if ($x -ge 0 -and $f[$x] -match '^[0-9.]+$') { [double]$f[$x] } else { $null } }
      $inside = $at -ge $w0.AddSeconds(-0.5) -and $at -le $w1.AddSeconds(0.5)
      $smv = & $get 'sm'
      if (-not $inside -and ($null -eq $smv -or $smv -lt 50 -or ($at -ge $w0.AddSeconds(-2) -and $at -le $w1.AddSeconds(2)))) { continue }
      $set = $sets[$(if ($inside) { 'in' } else { 'out' })]
      foreach ($n in 'pwr', 'sm', 'mem', 'pclk') { $v = & $get $n; if ($null -ne $v) { $set[$n].Add($v) } }
    }
    $fmt = { param($l) if ($l.Count) { $l.Sort(); '{0:F0} ({1:F0}-{2:F0})' -f $l[[int][math]::Floor(0.5 * ($l.Count - 1))], $l[[int][math]::Floor(0.1 * ($l.Count - 1))], $l[[int][math]::Floor(0.9 * ($l.Count - 1))] } else { 'n/a' } }
    ''
    $i_ = $sets['in']; $o_ = $sets['out']
    "The card over the captured window ($($w0.ToString('HH:mm:ss')) to $($w1.ToString('HH:mm:ss')), $($i_.pwr.Count) seconds of dmon): power $(& $fmt $i_.pwr) W, sm $(& $fmt $i_.sm) %, mem $(& $fmt $i_.mem) %, clock $(& $fmt $i_.pclk) MHz"
    "The flight's other busy seconds (sm at least 50, outside the window, $($o_.pwr.Count) of them): power $(& $fmt $o_.pwr) W, sm $(& $fmt $o_.sm) %, mem $(& $fmt $o_.mem) %, clock $(& $fmt $o_.pclk) MHz"
  }
  $stateFile = Join-Path $Out 'state.txt'
  if (Test-Path $stateFile) { ''; 'The machine at the flight''s ends:'; Get-Content $stateFile | ForEach-Object { '  ' + $_ } }
  Stop-Phase 'label-free'
  ''; Complete-Reduction
  exit 0
}

$ranges = @($labels | ForEach-Object { [pscustomobject]@{ start = $_[0]; end = $_[1]; text = $(if ($strings.ContainsKey($_[2])) { $strings[$_[2]] } else { "string $($_[2])" }) } } | Sort-Object start)
"labels: $($ranges.Count) GPU ranges of $(@($ranges.text | Select-Object -Unique).Count) passes, $workloads unlabelled workloads; $($ts.Count) metric rows of $($metricIndex.Count) metrics"

# The join: the samples grouped by time (one group a sampling instant), every group to every label
# range holding it ([start, end)), sweeping both in time order.
$acc = @{}    # pass -> list of double[] (one per sampling instant)
$time = @{}; $count = @{}
foreach ($r in $ranges) { $time[$r.text] = $time[$r.text] + ($r.end - $r.start); $count[$r.text] = $count[$r.text] + 1 }
$open = [Collections.Generic.List[object]]::new(); $ri = 0
$joinTimes = [Collections.Generic.List[long]]::new()
$joinRows = [EngineNsys.ExportReader]::Rows($ts, $ms, $vs, $nCols, $joinTimes)   # the instants, built in C# (T287)
for ($at = 0; $at -lt $joinRows.Count; $at++) {
  $t = $joinTimes[$at]; $row = $joinRows[$at]
  Set-Derived $row
  while ($ri -lt $ranges.Count -and $ranges[$ri].start -le $t) { $open.Add($ranges[$ri]); $ri++ }
  for ($k = $open.Count - 1; $k -ge 0; $k--) { if ($open[$k].end -le $t) { $open.RemoveAt($k) } }
  # Each open range's pass once, first seen first (a set, as in the read by starts' cross-table; T287).
  $passes = [Collections.Generic.List[string]]::new()
  if ($open.Count) { $seenP = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal); foreach ($x in $open) { if ($seenP.Add([string]$x.text)) { $passes.Add([string]$x.text) } } }
  else { $passes.Add('(none)') }
  foreach ($p in $passes) { if (-not $acc.ContainsKey($p)) { $acc[$p] = [Collections.Generic.List[double[]]]::new() }; $acc[$p].Add($row) }
}
function Get-Pct($p, $c, $q) {
  if ($c -lt 0 -or -not $acc.ContainsKey($p)) { return [double]::NaN }
  $l = [EngineNsys.ExportReader]::Sorted($acc[$p], $c)   # sorted in C# (T287)
  if ($l.Length -eq 0) { return [double]::NaN }
  return $l[[int][math]::Floor($q * ($l.Length - 1))]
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
  $share = if ($p -ne '(none)' -and $total) { '{0:F1}%' -f (100 * $time[$p] / $total) } else { '' }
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
    $j = [EngineNsys.FrameLine]::WithoutZones($l) | ConvertFrom-Json -Depth 8   # as Read-FrameRecords (R289)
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
Stop-Phase 'labels'
''; Complete-Reduction
