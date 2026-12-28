<#
  Frame budgets (ADR-0018; docs/plan/11-performance-principles.md §11.1; docs/subsystems/bench.md,
  "Frame budgets"): the rules tools/frame-budget.ps1 applies, kept apart from the runs so that
  tools/frame-budget.Tests.ps1 can hold them with no GPU.

  A budget file (content/budgets/frame-budgets.json) names one machine and a set of runs — a path
  scene, its camera path, a resolution and the flags it is flown with — and for each run the GPU
  milliseconds per pass, at the median and the p99 of the path's frames, that the run is allowed,
  with where each number came from and who set it. A run's flythrough summary
  (`engine.scene.FlythroughSummary`, what engine-view --benchmark writes last) is compared line by
  line: a number is over when it passes `budget * (1 + pct / 100) + ms` for its statistic's
  tolerance. The relative part is for the passes that cost milliseconds, the absolute part for the
  ones that cost hundredths, where a timer's own jitter is the whole difference.

  A run that is over on a quiet machine fails the gate. A run that is over on a busy one says so
  and is inconclusive — its numbers are upper bounds (bench.md, "Measuring on a shared machine") —
  and a run within budget passes whatever the machine was doing, since an upper bound under the
  limit is under it.

  **A run holds a budget per session state** (roadmap T161; bench.md, "Frame budgets"): with the
  Windows session locked the card idles its clocks and a light scene reads two to nine times slower,
  so a locked flight and an unlocked one are two different cards. `budgets.locked` and
  `budgets.unlocked` sit side by side under each run, a summary is compared only with the set of
  the state its `machine_state` recorded, and a state with no set is a verdict of its own
  ('nobaseline') rather than a comparison with the other state's numbers.
#>

Set-StrictMode -Version Latest

$script:Format = 'engine.frame-budgets.v2'
$script:Stats = @('median', 'p99')
$script:Sessions = @('locked', 'unlocked')

# The budget file, checked for the shape the rest of this module reads. Throws naming the problem.
function Read-FrameBudget {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  if (-not (Test-Path -LiteralPath $Path)) { throw "frame-budget: no budget file at $Path" }
  $budget = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
  Assert-FrameBudget $budget
  return $budget
}

function Assert-FrameBudget($budget) {
  # A missing field reads as null here, so the sentence below names it instead of strict mode's.
  Set-StrictMode -Off
  if ($budget.format -ne $script:Format) { throw "frame-budget: format is '$($budget.format)', not '$script:Format'" }
  if (-not $budget.machine -or -not $budget.machine.device) { throw 'frame-budget: no machine.device to hold the budgets on' }
  foreach ($kind in @('gpu', 'cpu')) {
    $t = $budget.tolerance.$kind
    if ($null -eq $t) { throw "frame-budget: no tolerance.$kind" }
    foreach ($s in $script:Stats) {
      if ($null -eq $t.$s -or $null -eq $t.$s.pct -or $null -eq $t.$s.ms) { throw "frame-budget: tolerance.$kind.$s needs pct and ms" }
    }
  }
  # The pair's floor (T253) is optional, and so is each statistic in it: one with no floor is never
  # held by a pair. One that is there needs both parts. A floor comes with its chain's end,
  # `chain_most` (a whole number, 1 or more): a run whose previous binary rests on that many pairs in
  # a row is not paired again (Test-FrameBudgetPair), so a floor never governs a run without one.
  if ($null -ne $budget.tolerance.pair) {
    $most = $budget.tolerance.pair.PSObject.Properties['chain_most']
    $whole = ($null -ne $most) -and (($most.Value -is [long]) -or ($most.Value -is [int]))
    if (-not $whole -or [long]$most.Value -lt 1) { throw 'frame-budget: tolerance.pair needs chain_most, a whole number of 1 or more' }
    foreach ($kp in $budget.tolerance.pair.PSObject.Properties) {
      if ($kp.Name -eq 'chain_most') { continue }
      if ($kp.Name -notin @('gpu', 'cpu')) { throw "frame-budget: tolerance.pair.$($kp.Name) is not gpu or cpu" }
      foreach ($sp in $kp.Value.PSObject.Properties) {
        if ($sp.Name -notin $script:Stats) { throw "frame-budget: tolerance.pair.$($kp.Name).$($sp.Name) is not median or p99" }
        if ($null -eq $sp.Value.pct -or $null -eq $sp.Value.ms) { throw "frame-budget: tolerance.pair.$($kp.Name).$($sp.Name) needs pct and ms" }
      }
    }
  }
  $seen = @{}
  foreach ($run in @($budget.runs)) {
    if (-not $run.id) { throw 'frame-budget: a run without an id' }
    if ($seen.ContainsKey($run.id)) { throw "frame-budget: run id '$($run.id)' appears twice" }
    $seen[$run.id] = $true
    foreach ($field in @('scene', 'path', 'width', 'height')) {
      if ($null -eq $run.$field) { throw "frame-budget: run '$($run.id)' has no $field" }
    }
    if ($null -ne $run.PSObject.Properties['gpu_ms'] -or $null -ne $run.PSObject.Properties['baseline']) {
      throw "frame-budget: run '$($run.id)' has gpu_ms or baseline outside budgets.<session>: a budget belongs to the session state it was flown in (budgets.locked, budgets.unlocked)"
    }
    if ($null -eq $run.budgets) { throw "frame-budget: run '$($run.id)' has no budgets (budgets.locked or budgets.unlocked)" }
    $names = @($run.budgets.PSObject.Properties | ForEach-Object { $_.Name })
    if ($names.Count -eq 0) { throw "frame-budget: run '$($run.id)' has no budgets (budgets.locked or budgets.unlocked)" }
    foreach ($name in $names) {
      if ($name -notin $script:Sessions) { throw "frame-budget: run '$($run.id)' budgets.$name is not a session state ($($script:Sessions -join ', '))" }
      $set = $run.budgets.$name
      $where = "run '$($run.id)' budgets.$name"
      if ($null -eq $set.gpu_ms -or $null -eq $set.gpu_ms.total) { throw "frame-budget: $where budgets no gpu_ms.total" }
      foreach ($line in (Get-BudgetLines $set)) {
        foreach ($s in $script:Stats) {
          if ($null -eq $line.Value.$s) { throw "frame-budget: $where $($line.Name) has no $s" }
        }
      }
      if ($null -eq $set.baseline -or -not $set.baseline.by -or -not $set.baseline.reason -or -not $set.baseline.date) {
        throw "frame-budget: $where does not say who set its budget, when and why (baseline.by, .date, .reason)"
      }
    }
  }
}

# The budgeted lines of one session's set: every pass under gpu_ms, and cpu_ms when it has one.
function Get-BudgetLines($set) {
  $lines = @()
  foreach ($p in $set.gpu_ms.PSObject.Properties) {
    $lines += [pscustomobject]@{ Kind = 'gpu'; Name = "gpu_ms.$($p.Name)"; Pass = $p.Name; Value = $p.Value }
  }
  if ($null -ne $set.PSObject.Properties['cpu_ms'] -and $null -ne $set.cpu_ms) {
    $lines += [pscustomobject]@{ Kind = 'cpu'; Name = 'cpu_ms'; Pass = ''; Value = $set.cpu_ms }
  }
  return $lines
}

<#
  The session state a summary was flown in, from its `machine_state` (bench.md, "Measuring on a
  shared machine": `session_locked` at the start and at the end, null where it is unknown):
    'locked'    locked at both ends, or at one with the other unknown
    'unlocked'  unlocked at both ends, or at one with the other unknown
    'changed'   locked at one end and unlocked at the other: the flight measured two cards
    'unknown'   neither end says (a machine with no session to read, or no machine_state)
#>
function Get-SessionState {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Summary)
  if (-not $Summary.PSObject.Properties['machine_state'] -or $null -eq $Summary.machine_state) { return 'unknown' }
  $ends = @()
  foreach ($end in @('start', 'end')) {
    $s = if ($Summary.machine_state.PSObject.Properties[$end]) { $Summary.machine_state.$end } else { $null }
    if ($null -eq $s -or -not $s.PSObject.Properties['session_locked'] -or $null -eq $s.session_locked) { continue }
    $ends += $(if ([bool]$s.session_locked) { 'locked' } else { 'unlocked' })
  }
  $distinct = @($ends | Select-Object -Unique)
  if ($distinct.Count -eq 0) { return 'unknown' }
  if ($distinct.Count -gt 1) { return 'changed' }
  return $distinct[0]
}

# A run's budget set for one session state, or $null when the run holds none for it.
function Get-SessionBudget($Run, [string]$Session) {
  if ($null -eq $Run.PSObject.Properties['budgets'] -or $null -eq $Run.budgets) { return $null }
  $p = $Run.budgets.PSObject.Properties[$Session]
  if ($null -eq $p) { return $null }
  return $p.Value
}

# The session states a run holds budgets for, with each one's date: "locked (2026-10-12)".
function Format-RunSessions($Run) {
  $held = @()
  foreach ($name in $script:Sessions) {
    $set = Get-SessionBudget $Run $name
    if ($null -ne $set) { $held += "$name ($($set.baseline.date))" }
  }
  if ($held.Count -eq 0) { return 'none' }
  return ($held -join ', ')
}

# engine-view's arguments for a run, after the executable: the run's scene and path from the
# repository root, offscreen, its resolution and views, its own flags, and the benchmark's.
function Get-FrameBudgetArgs {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Run, [Parameter(Mandatory)] [string]$Root,
        [Parameter(Mandatory)] [string]$Jsonl, [int]$WaitQuiet = 0, [string]$Ddc = '')
  $argv = @('--scene', [IO.Path]::Combine($Root, $Run.scene), '--camera-path', [IO.Path]::Combine($Root, $Run.path),
            '--offscreen', '--benchmark', $Jsonl,
            '--width', "$($Run.width)", '--height', "$($Run.height)")
  if ($Run.PSObject.Properties['views'] -and $Run.views -and $Run.views -ne 'single') { $argv += @('--views', "$($Run.views)") }
  $repeat = if ($Run.PSObject.Properties['repeat'] -and $Run.repeat) { [int]$Run.repeat } else { 1 }
  $warmup = if ($Run.PSObject.Properties['warmup'] -and $null -ne $Run.warmup) { [int]$Run.warmup } else { 60 }
  $argv += @('--repeat', "$repeat", '--warmup', "$warmup")
  if ($Run.PSObject.Properties['args']) { $argv += @($Run.args | ForEach-Object { "$_" }) }
  if ($WaitQuiet -gt 0) { $argv += @('--wait-quiet', "$WaitQuiet") }
  # One derived-data root named for both sides of a pair (T253): a binary copied out of its checkout
  # finds none by itself and decodes its textures at load, which moved the erg's resolve by 0.09 ms
  # (bench.md, "The erg's walk at the edge, and a pairing that lied").
  if ($Ddc) { $argv += @('--ddc', $Ddc) }
  return $argv
}

function Get-FrameBudgetLimit([double]$Budget, [double]$Pct, [double]$Ms) {
  return $Budget * (1.0 + $Pct / 100.0) + $Ms
}

# The summary's number for a budgeted line, or $null when the summary has no such line.
function Get-MeasuredValue($summary, $line, [string]$stat) {
  $parent = if ($line.Kind -eq 'cpu') { $summary } else { $summary.PSObject.Properties['gpu_ms'].Value }
  $name = if ($line.Kind -eq 'cpu') { 'cpu_ms' } else { $line.Pass }
  if ($null -eq $parent) { return $null }
  $node = $parent.PSObject.Properties[$name]
  if ($null -eq $node -or $null -eq $node.Value) { return $null }
  $v = $node.Value.PSObject.Properties[$stat]
  if ($null -eq $v -or $null -eq $v.Value) { return $null }
  return [double]$v.Value
}

<#
  **The frame thread's two modes, said and never judged** (roadmap T221; bench.md, "The frame
  thread's two modes"). On this machine a flight's `cpu_ms` is often two-moded: most frames in a
  fast mode and a share in a slow mode 2.3 to 3 times dearer, every section of the frame by the same
  factor. A verdict prints the share and the two modes' medians beside the whole median so that a
  reader of a green gate sees a share that jumped; **nothing here decides a verdict**: the frame
  thread's median is judged whole, as it always was. A judge by the fast mode alone was tried and
  refused (T221's review): every fast frame is at or under the split, so its median can cross a limit
  only when the p10 itself is over half of it, and a cost on every second or third frame, or a change
  that makes some frames cheaper while the rest grow, would pass.

  The split is twice the flight's 10th percentile: a frame over it is counted in the slow mode.
#>
$script:SlowSplit = 2.0

# The frame thread's `cpu_ms` of every frame record in a flight's .jsonl (the lines with a `frame`;
# the summary, which has none, is left out). An empty array for a file of summaries alone.
function Read-FrameCpu {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  $out = [System.Collections.Generic.List[double]]::new()
  if (-not (Test-Path -LiteralPath $Path)) { return , $out.ToArray() }
  foreach ($text in [IO.File]::ReadLines($Path)) {
    if ([string]::IsNullOrWhiteSpace($text)) { continue }
    $doc = $null
    try { $doc = [System.Text.Json.JsonDocument]::Parse($text) } catch { continue }
    try {
      $root = $doc.RootElement
      if ($root.ValueKind -ne [System.Text.Json.JsonValueKind]::Object) { continue }
      $frame = [System.Text.Json.JsonElement]::new()
      $cpu = [System.Text.Json.JsonElement]::new()
      if ($root.TryGetProperty([string]'frame', [ref]$frame) -and $root.TryGetProperty([string]'cpu_ms', [ref]$cpu) -and
          $cpu.ValueKind -eq [System.Text.Json.JsonValueKind]::Number) {
        $out.Add($cpu.GetDouble())
      }
    } finally { $doc.Dispose() }
  }
  return , $out.ToArray()
}

# The two modes of a flight's per-frame `cpu_ms`, as numbers: the frames, the p10 and the split, the
# fast mode's median, the slow share and the slow mode's median (null with no slow frame), and the
# whole flight's median. $null for a flight with no frame records.
function Get-CpuModes {
  [CmdletBinding()]
  param([AllowEmptyCollection()] [double[]]$Frames = @())
  $n = @($Frames).Count
  if ($n -eq 0) { return $null }
  $sorted = [double[]]@($Frames)
  [Array]::Sort($sorted)
  $p10 = $sorted[[int][math]::Floor(0.1 * $n)]
  $split = $script:SlowSplit * $p10
  $fast = 0
  while ($fast -lt $n -and $sorted[$fast] -le $split) { $fast++ }
  $slow = $n - $fast
  return [pscustomobject][ordered]@{
    Frames = $n; P10 = $p10; Split = $split
    FastMedian = $(if ($fast -gt 0) { $sorted[[int][math]::Floor($fast / 2)] } else { $null })
    SlowShare = $slow / $n
    SlowMedian = $(if ($slow -gt 0) { $sorted[$fast + [int][math]::Floor($slow / 2)] } else { $null })
    WholeMedian = $sorted[[int][math]::Floor($n / 2)]
  }
}

<#
  **The flight's frame thread, pinned** (roadmap T221; bench.md, "The frame thread pinned"). The
  slow mode above goes when the frame thread stays on one logical CPU: so the tool pins it, from
  outside the process, before the first frame, and judges the whole median as before. engine-view's
  offscreen flight runs its frames on the process's main thread (`main` calls `run_offscreen`), the
  first thread the process has, which is the one pinned; its loader's and sound's threads stay free.

  Which CPU, by rule and never by a number of one machine: the first logical CPU of the third
  physical core (core 2, or the last core of a smaller machine), Windows numbering a core's
  hyperthreads next to each other. Core 0 is where the system's interrupts and deferred calls land
  by default, core 1 its neighbour; the third is the first that neither usually holds, and it is
  where T221's experiment pinned. -FrameCpu <n> names another, -FrameCpu free flies the thread
  free as before T221. A pin within the first processor group only (64 logical CPUs).
#>
function Get-FrameCpuChoice([int]$Cores, [int]$Logical) {
  if ($Cores -lt 1 -or $Logical -lt $Cores) { throw "frame-budget: no CPU rule for $Cores cores and $Logical logical CPUs" }
  $perCore = [math]::Max(1, [math]::Floor($Logical / $Cores))
  $core = [math]::Min(2, $Cores - 1)
  return [int]($core * $perCore)
}

# -FrameCpu's value to a logical CPU, or -1 for a free frame thread: 'auto' is the rule above over
# the machine's own counts (or free where the tool cannot pin: not Windows), 'free' is free, and a
# number is that CPU, refused past the first processor group or the machine's logical CPUs.
function Resolve-FrameCpu([string]$Value, [int]$Cores, [int]$Logical, [bool]$CanPin = $true) {
  if ($Value -eq 'free') { return -1 }
  if ($Value -eq 'auto') { if (-not $CanPin) { return -1 }; return Get-FrameCpuChoice -Cores $Cores -Logical $Logical }
  $n = 0
  if (-not [int]::TryParse($Value, [ref]$n)) { throw "frame-budget: -FrameCpu is 'auto', 'free' or a logical CPU, not '$Value'" }
  if (-not $CanPin) { throw 'frame-budget: -FrameCpu <n> pins on Windows only' }
  if ($n -lt 0 -or $n -ge [math]::Min($Logical, 64)) { throw "frame-budget: no logical CPU $n here (0 to $([math]::Min($Logical, 64) - 1))" }
  return $n
}

# The machine's physical cores and logical CPUs (Windows: every socket's).
function Get-CpuCounts {
  $p = @(Get-CimInstance Win32_Processor)
  return [pscustomobject]@{ Cores = [int](($p | Measure-Object NumberOfCores -Sum).Sum); Logical = [int](($p | Measure-Object NumberOfLogicalProcessors -Sum).Sum) }
}

function Initialize-ThreadPinApi {
  if ('EngineFrameBudget.ThreadPin' -as [type]) { return }
  Add-Type -Namespace EngineFrameBudget -Name ThreadPin -MemberDefinition @'
[DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr OpenThread(uint access, bool inherit, uint id);
[DllImport("kernel32.dll", SetLastError = true)] public static extern UIntPtr SetThreadAffinityMask(IntPtr thread, UIntPtr mask);
[DllImport("kernel32.dll", SetLastError = true)] public static extern bool CloseHandle(IntPtr handle);
'@
}

# A listed thread's id and start time, the time $null for a thread that has ended since the list was
# taken: each read of a start time opens the thread again, and .NET answers one that is gone with an
# InvalidOperationException. Any other failure (access refused) is thrown on. The getter is called as
# a method because PowerShell reads a property whose getter throws as $null, whatever it threw.
function Get-ThreadStart($Thread) {
  $started = $null
  try { $started = $Thread.get_StartTime() }
  catch { if ($_.Exception.GetBaseException() -isnot [InvalidOperationException]) { throw } }
  return [pscustomobject]@{ Id = $Thread.Id; Started = $started }
}

# The thread to pin among these (Id, Started): the earliest start of those that have not ended, or
# $null. On a second look too: engine-view's frames run on the process's main thread, which lives
# until the process ends, so a thread that ended was never the frame thread of a flight that is
# judged, and the earliest of the living is.
function Select-FrameThread([AllowEmptyCollection()] [object[]]$Threads = @()) {
  return $Threads | Where-Object { $null -ne $_.Started } | Sort-Object Started | Select-Object -First 1
}

# Whether OpenThread's error says the thread is gone: ERROR_INVALID_PARAMETER (87), its answer to an
# id that names no thread. Access refused (5), or anything else, is an answer and not a reason to look again.
function Test-ThreadGone([int]$Code) { return $Code -eq 87 }

# Pins a just-started process's first thread to `Cpu`, before its first frame. Returns the pin's
# record: Asked, Cpu, Thread, Applied, Held (every look since found the mask as set), Looks, Why.
function Set-FrameThreadPin {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [System.Diagnostics.Process]$Process, [Parameter(Mandatory)] [int]$Cpu)
  $pin = [pscustomobject]@{ Asked = $true; Cpu = $Cpu; Thread = 0; Applied = $false; Held = $false; Looks = 0; Why = ''; Handle = [IntPtr]::Zero }
  try {
    Initialize-ThreadPinApi
    $h = [IntPtr]::Zero
    $why = 'the process had no thread to pin'
    # The thread list can be empty for the first moments of a process, and a listed thread can end
    # before it is opened (T405): look again for up to 2 s.
    for ($i = 0; $i -lt 100 -and $h -eq [IntPtr]::Zero -and -not $Process.HasExited; $i++) {
      $Process.Refresh()
      $first = Select-FrameThread @(foreach ($t in $Process.Threads) { Get-ThreadStart $t })
      if ($null -ne $first) {
        $pin.Thread = $first.Id
        # THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION
        $h = [EngineFrameBudget.ThreadPin]::OpenThread(0x0060, $false, [uint32]$first.Id)
        if ($h -ne [IntPtr]::Zero) { break }
        $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        $why = "OpenThread failed ($code)"
        if (-not (Test-ThreadGone $code)) { break }
      }
      Start-Sleep -Milliseconds 20
    }
    if ($h -eq [IntPtr]::Zero) { $pin.Why = $why; return $pin }
    $pin.Handle = $h
    $old = [EngineFrameBudget.ThreadPin]::SetThreadAffinityMask($h, [UIntPtr]([uint64]1 -shl $Cpu))
    if ($old -eq [UIntPtr]::Zero) { $pin.Why = "SetThreadAffinityMask failed ($([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"; return $pin }
    $pin.Applied = $true
    $pin.Held = $true
  } catch { $pin.Why = "$($_.Exception.Message)" }
  return $pin
}

# What a look says of the pin, from what SetThreadAffinityMask returned (`Old`, the mask the thread
# had, or zero when the call failed, with its error in `Code`). A look after the process has gone is
# not counted. A failed call read no mask, so it is no look that held and none that found another;
# with the process still there the pin is not known to hold, and a CPU taken out of the process's
# own mask fails the call just so, so it does not count as held.
function Add-FramePinLook($Pin, [UIntPtr]$Old, [int]$Code, [bool]$Exited) {
  if ($Exited) { return }
  if ($Old -eq [UIntPtr]::Zero) { $Pin.Held = $false; $Pin.Why = "a look could not be taken: SetThreadAffinityMask failed ($Code)"; return }
  $Pin.Looks++
  if ($Old -ne [UIntPtr]([uint64]1 -shl $Pin.Cpu)) { $Pin.Held = $false; $Pin.Why = "a look found the frame thread's mask at 0x{0:x}" -f [uint64]$Old }
}

# A look during the flight: setting the same mask again returns the mask the thread had, so a look
# that finds another mask says the pin did not hold (and sets it again).
function Test-FrameThreadPin {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Pin, [Parameter(Mandatory)] [System.Diagnostics.Process]$Process)
  if (-not $Pin.Applied -or $Pin.Handle -eq [IntPtr]::Zero) { return }
  $mask = [UIntPtr]([uint64]1 -shl $Pin.Cpu)
  $old = [EngineFrameBudget.ThreadPin]::SetThreadAffinityMask($Pin.Handle, $mask)
  # The error is read before HasExited, which makes system calls of its own.
  $code = if ($old -eq [UIntPtr]::Zero) { [Runtime.InteropServices.Marshal]::GetLastWin32Error() } else { 0 }
  Add-FramePinLook -Pin $Pin -Old $old -Code $code -Exited ([bool]$Process.HasExited)
}

function Close-FrameThreadPin($Pin) {
  if ($null -ne $Pin -and $Pin.Handle -ne [IntPtr]::Zero) { [void][EngineFrameBudget.ThreadPin]::CloseHandle($Pin.Handle); $Pin.Handle = [IntPtr]::Zero }
}

# The pin's words on a run's line.
function Format-FramePin($Pin) {
  if ($null -eq $Pin -or -not $Pin.Asked) { return 'frame thread free' }
  if ($Pin.Applied -and $Pin.Held) { return "frame thread pinned to CPU $($Pin.Cpu), held ($($Pin.Looks) looks)" }
  if ($Pin.Applied) { return "frame thread pinned to CPU $($Pin.Cpu), not held: $($Pin.Why)" }
  return "frame thread could not be pinned to CPU $($Pin.Cpu): $($Pin.Why)"
}

# One line for a flight's modes, said beside the verdict and deciding nothing.
function Format-CpuModes($Modes) {
  if ($null -eq $Modes) { return 'cpu_ms modes: no frame records' }
  $slowMode = if ($null -ne $Modes.SlowMedian) { ', slow mode {0:N3} ms' -f $Modes.SlowMedian } else { '' }
  # The share as N1 and a sign, not P1: P1's pattern is the culture's ("53.2 %" in the invariant one).
  return 'cpu_ms modes (said, not judged): slow share {0:N1}%, fast mode {1:N3} ms{2}; whole median {3:N3} ms judged (split {4:N3})' -f
    (100.0 * $Modes.SlowShare), $Modes.FastMedian, $slowMode, $Modes.WholeMedian, $Modes.Split
}

<#
  **Other programs' share of the GPU through a flight** (T230; bench.md, "Frame budgets"). The
  summary's `machine_state` is two looks, one at each end of the flight, and batch 75's follow-up
  gate flew `endless-surround3-rt` over three p99 lines on a machine those looks called quiet while
  4 to 5 % of the GPU was in the desktop's other programs' hands. With `frame-budget.ps1 -GpuShare`
  the share is sampled at every look of the pinned flight's loop: the 3D, compute and copy engines
  of the adapter the flight's own process uses, every other process summed per engine, the busiest
  engine taken. **It decides nothing**: it is printed beside the verdict against a provisional
  threshold and kept in the flight's file and report.json, and no verdict changes by it.
#>
$script:GpuShareThresholdPct = 2.0

# One look's share from the counter samples (Path, CookedValue). An instance is
# `pid_<n>_luid_<a>_<b>_phys_<p>_eng_<e>_engtype_<type>`; only the 3D, compute and copy engines
# count (a browser's video decode does not), and only those of the adapters on which -ExcludePid
# (the flight) has an instance. $null when no sample names such an engine, or when the flight has
# none yet (its device is not open, so its adapter cannot be told).
function ConvertFrom-GpuEngineSamples {
  param([AllowEmptyCollection()] [object[]]$Samples = @(), [int]$ExcludePid = -1)
  $rows = foreach ($s in $Samples) {
    if ($null -eq $s) { continue }
    if ("$($s.Path)" -notmatch '(?i)pid_(\d+)_luid_(\w+?)_(\w+?)_phys_(\d+)_eng_(\d+)_engtype_(3d|compute|copy)') { continue }
    [pscustomobject]@{ Pid = [int]$Matches[1]; Adapter = "$($Matches[2])_$($Matches[3])_$($Matches[4])".ToLowerInvariant()
                       Engine = "$($Matches[2])_$($Matches[3])_$($Matches[4])_$($Matches[5])".ToLowerInvariant(); Value = [double]$s.CookedValue }
  }
  $rows = @($rows)
  if ($rows.Count -eq 0) { return $null }
  $adapters = @($rows | Where-Object { $_.Pid -eq $ExcludePid } | ForEach-Object { $_.Adapter } | Sort-Object -Unique)
  if ($adapters.Count -eq 0) { return $null }
  $engines = @{}
  foreach ($r in $rows) {
    if ($r.Adapter -notin $adapters) { continue }
    if (-not $engines.ContainsKey($r.Engine)) { $engines[$r.Engine] = 0.0 }
    if ($r.Pid -ne $ExcludePid) { $engines[$r.Engine] += $r.Value }
  }
  $max = 0.0
  foreach ($v in $engines.Values) { if ($v -gt $max) { $max = $v } }
  return [math]::Min(100.0, $max)
}

# One look at other programs' share of the GPU, in percent, or $null where the counters cannot be
# read. Through the counters' WMI class rather than Get-Counter: on the gate's machine, with about
# 1,150 engine instances, a Get-Counter look took 7 to 8 s, the class's 0.5 s once warm (4.3 s the
# first). A query is given 5 s: a wedged one must not hang a flight that holds the GPU lock.
function Read-GpuOthersShare([int]$ExcludePid) {
  try {
    $rows = @(Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -Property Name, UtilizationPercentage -OperationTimeoutSec 5 -ErrorAction Stop)
    $samples = @($rows | ForEach-Object { [pscustomobject]@{ Path = "$($_.Name)"; CookedValue = [double]$_.UtilizationPercentage } })
    return ConvertFrom-GpuEngineSamples -Samples $samples -ExcludePid $ExcludePid
  } catch { return $null }
}

# The flight's samples summarized for the report: their count, mean and most, beside the
# provisional threshold. A summary and nothing more: no verdict reads it.
function Get-GpuShareSummary {
  param([AllowEmptyCollection()] [double[]]$Samples = @(), [double]$ThresholdPct = $script:GpuShareThresholdPct)
  $n = @($Samples).Count
  $mean = if ($n) { ($Samples | Measure-Object -Average).Average } else { $null }
  $max = if ($n) { ($Samples | Measure-Object -Maximum).Maximum } else { $null }
  [pscustomobject]@{
    Samples = @($Samples); Count = $n; MeanPct = $mean; MaxPct = $max; ThresholdPct = $ThresholdPct
    Provisional = $true; PastThreshold = ($n -gt 0 -and $mean -gt $ThresholdPct); Decides = $false
  }
}

function Format-GpuShare($Share) {
  if ($null -eq $Share -or $Share.Count -eq 0) { return "other programs' GPU share not sampled through the flight" }
  $past = if ($Share.PastThreshold) { 'past' } else { 'under' }
  "other programs' GPU share through the flight {0:N1}% mean, {1:N1}% at most, {2} looks, {3} the provisional {4:N1}% (decides nothing)" -f `
    $Share.MeanPct, $Share.MaxPct, $Share.Count, $past, $Share.ThresholdPct
}

<#
  **A common rise: every pass of a frame dearer by a like amount** (T230; bench.md, "A common rise,
  read from the flight's own records"). A change to the engine makes a pass dearer by what that pass
  does; a card held by something else is read here as a rise of one size whatever the pass costs. So
  the flight's own frame records are reduced to the frames that rose so, with no sampler beside the
  flight. **It decides nothing**: a block of report.json and a line beside the verdict, and no
  verdict, row, limit or exit code reads it.

  The rule, over one flight's records:
    - the judged passes are the `gpu_ms` buckets whose median over the flight is TimedMs or more,
      less the sums (`total`, `rt`, `shadow`) and the remainder (`unbucketed`), which would carry a
      rise once per zone they add up;
    - a pass's rise on a frame is its milliseconds less its own median over the flight;
    - the frame's size is the median of its passes' rises, and the frame is a common rise when the
      size is FloorMs or more and every judged pass rose by between (1 - Band) and (1 + Band) of it.
  A frame whose record lacks one of the judged passes, or holds a null for it, is not read and never
  counts. Fewer than MinPasses judged passes, or MinFrames frames read, is no reading, with why.
  A judged bucket that sums several zones (`cull`, at one view too) can carry a rise once a zone, past
  the band: such a frame is in EveryPassUpUnlike and not in Common, so the two are read together.

  The three numbers are reasoned from the row's records and not yet fitted to a flight read with
  the rule; the page says from what.
#>
$script:CommonRise = @{
  Sums = @('total', 'rt', 'shadow', 'unbucketed')
  TimedMs = 0.001; FloorMs = 0.3; Band = 0.5; MinPasses = 3; MinFrames = 100
}

# Every frame record of a flight's .jsonl with its passes: { Repeat, Frame, Passes }, Passes a table
# of the record's `gpu_ms` (a pass whose value is no number is there as $null), or $null for a record
# with none. The summary, which has no `frame`, is left out. An empty array for a file with no record.
function Read-FramePasses {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  $out = [System.Collections.Generic.List[object]]::new()
  if (-not (Test-Path -LiteralPath $Path)) { return , $out.ToArray() }
  $number = [System.Text.Json.JsonValueKind]::Number
  $object = [System.Text.Json.JsonValueKind]::Object
  foreach ($text in [IO.File]::ReadLines($Path)) {
    if ([string]::IsNullOrWhiteSpace($text)) { continue }
    $doc = $null
    try { $doc = [System.Text.Json.JsonDocument]::Parse($text) } catch { continue }
    try {
      $root = $doc.RootElement
      if ($root.ValueKind -ne $object) { continue }
      $frame = [System.Text.Json.JsonElement]::new()
      $repeat = [System.Text.Json.JsonElement]::new()
      $gpu = [System.Text.Json.JsonElement]::new()
      if (-not $root.TryGetProperty([string]'frame', [ref]$frame) -or $frame.ValueKind -ne $number) { continue }
      $turn = if ($root.TryGetProperty([string]'repeat', [ref]$repeat) -and $repeat.ValueKind -eq $number) { $repeat.GetInt64() } else { [long]0 }
      $passes = $null
      if ($root.TryGetProperty([string]'gpu_ms', [ref]$gpu) -and $gpu.ValueKind -eq $object) {
        $passes = @{}
        foreach ($p in $gpu.EnumerateObject()) { $passes[$p.Name] = $(if ($p.Value.ValueKind -eq $number) { $p.Value.GetDouble() } else { $null }) }
      }
      $out.Add([pscustomobject]@{ Repeat = $turn; Frame = $frame.GetInt64(); Passes = $passes })
    } finally { $doc.Dispose() }
  }
  return , $out.ToArray()
}

# The value at `P` (0 to 1) of sorted values, between two neighbours by a straight line: engine-view's
# own rule for a summary's percentiles (systems/renderer/src/flythrough.cpp, `rank`), so a p99 taken
# here is the one the budget judged.
function Get-RankValue([double[]]$Sorted, [double]$P) {
  $at = $P * ($Sorted.Count - 1)
  $lo = [int][math]::Floor($at)
  $hi = [math]::Min($lo + 1, $Sorted.Count - 1)
  return $Sorted[$lo] + ($Sorted[$hi] - $Sorted[$lo]) * ($at - $lo)
}

# One pass's p99 over a flight's records less those whose index is in -LeftOut, as the summary takes
# it: a frame's figure is the median of its repeats, and the percentile is over the frames. $null when
# no record left carries the pass.
function Get-PassP99([object[]]$Frames, [string]$Pass, [System.Collections.Generic.HashSet[int]]$LeftOut) {
  $byFrame = @{}
  for ($i = 0; $i -lt $Frames.Count; $i++) {
    if ($LeftOut.Contains($i) -or $null -eq $Frames[$i].Passes) { continue }
    $v = $Frames[$i].Passes[$Pass]
    if ($null -eq $v) { continue }
    $key = $Frames[$i].Frame
    if (-not $byFrame.ContainsKey($key)) { $byFrame[$key] = [System.Collections.Generic.List[double]]::new() }
    $byFrame[$key].Add([double]$v)
  }
  if ($byFrame.Count -eq 0) { return $null }
  $figures = [double[]]::new($byFrame.Count)
  $n = 0
  foreach ($repeats in $byFrame.Values) {
    $repeats.Sort()
    $figures[$n++] = Get-RankValue $repeats.ToArray() 0.5
  }
  [Array]::Sort($figures)
  return Get-RankValue $figures 0.99
}

<#
  The reduction above over a flight's records (Read-FramePasses) and, for its last part, the run's
  rows (Test-FrameBudgetRun). A function of its arguments alone. Returns
    Decides                     $false, always
    Why                         '' when the flight was read, else why not (every count is then $null)
    Frames, Read                the records, and those that carry every judged pass
    Passes                      the judged passes' names
    FloorMs, Band               the rule's numbers
    Common                      the frames that are a common rise
    MedianMs, LargestMs         the size of those frames' rise ($null with none)
    Runs, LongestRun            the stretches of consecutive frames they come in, and the longest
    OnePassUp                   of the other frames read, those with one judged pass up by FloorMs or more
    OnePassUpBy                 those frames by the pass that was up: { Frames, MedianMs } for every judged
                                pass, in the order of Passes (MedianMs is $null with no frame)
    SomePassesUp,               of the others again, those with several judged passes up but not all, and
    EveryPassUpUnlike           with every one but by unlike amounts
    TotalUp, TotalUpMedianMs    of all the frames read, the common rises too, those whose `total` is over
                                its own median by FloorMs or more, and the median of that rise. `total` is
                                the sum of the timed zones, so a hold inside any one zone is in it once,
                                also one no judged pass holds (`shadow`'s own draw, an unnamed zone).
                                $null when no record carries a `total`
    Lines                       for each `gpu_ms` line over on its p99 with its median within its
                                limit: { Line, Measured, P99, Without, Limit }, the summary's figure,
                                the same taken here from every record, and from the records less the
                                common rises
  -Absent <why> is the block of a flight that could not be read at all.
#>
function Get-CommonRise {
  [CmdletBinding()]
  param([AllowEmptyCollection()] [object[]]$Frames = @(), [AllowEmptyCollection()] [object[]]$Rows = @(), [string]$Absent = '')
  $rule = $script:CommonRise
  $out = [pscustomobject][ordered]@{
    Decides = $false; Why = $Absent; Frames = $Frames.Count; Read = 0; Passes = @(); FloorMs = $rule.FloorMs; Band = $rule.Band
    Common = $null; MedianMs = $null; LargestMs = $null; Runs = $null; LongestRun = $null
    OnePassUp = $null; OnePassUpBy = $null; SomePassesUp = $null; EveryPassUpUnlike = $null
    TotalUp = $null; TotalUpMedianMs = $null; Lines = @()
  }
  if ($Absent) { return $out }
  $values = @{}
  $totals = [System.Collections.Generic.List[double]]::new()
  foreach ($f in $Frames) {
    if ($null -eq $f.Passes) { continue }
    if ($null -ne $f.Passes['total']) { $totals.Add([double]$f.Passes['total']) }
    foreach ($name in $f.Passes.Keys) {
      $v = $f.Passes[$name]
      if ($null -eq $v -or $name -in $rule.Sums) { continue }
      if (-not $values.ContainsKey($name)) { $values[$name] = [System.Collections.Generic.List[double]]::new() }
      $values[$name].Add([double]$v)
    }
  }
  if ($values.Count -eq 0) { $out.Why = 'no frame record carries a pass''s time'; return $out }
  $names = [System.Collections.Generic.List[string]]::new()
  $medians = [System.Collections.Generic.List[double]]::new()
  foreach ($name in @($values.Keys | Sort-Object)) {
    $values[$name].Sort()
    $median = Get-RankValue $values[$name].ToArray() 0.5
    if ($median -ge $rule.TimedMs) { $names.Add($name); $medians.Add($median) }
  }
  $count = $names.Count
  $out.Passes = $names.ToArray()
  if ($count -lt $rule.MinPasses) { $out.Why = "$count timed passes, fewer than the $($rule.MinPasses) a rise can be common to"; return $out }

  $common = [System.Collections.Generic.HashSet[int]]::new()
  $sizes = [System.Collections.Generic.List[double]]::new()
  $alone = @(foreach ($name in $names) { , [System.Collections.Generic.List[double]]::new() })
  $totalMedian = $null
  if ($totals.Count -gt 0) { $totals.Sort(); $totalMedian = Get-RankValue $totals.ToArray() 0.5 }
  $totalRises = [System.Collections.Generic.List[double]]::new()
  $read = 0; $one = 0; $some = 0; $unlike = 0; $runs = 0; $run = 0; $longest = 0
  for ($i = 0; $i -lt $Frames.Count; $i++) {
    $passes = $Frames[$i].Passes
    if ($null -eq $passes) { continue }
    $rises = [double[]]::new($count)
    $up = 0
    $upAt = -1
    $upBy = 0.0
    $whole = $true
    for ($k = 0; $k -lt $count; $k++) {
      $v = $passes[$names[$k]]
      if ($null -eq $v) { $whole = $false; break }
      $rises[$k] = [double]$v - $medians[$k]
      if ($rises[$k] -ge $rule.FloorMs) { $up++; $upAt = $k; $upBy = $rises[$k] }
    }
    if (-not $whole) { continue }
    $read++
    if ($null -ne $passes['total'] -and [double]$passes['total'] - $totalMedian -ge $rule.FloorMs) { $totalRises.Add([double]$passes['total'] - $totalMedian) }
    [Array]::Sort($rises)
    $size = Get-RankValue $rises 0.5
    if ($size -ge $rule.FloorMs -and $rises[0] -ge (1.0 - $rule.Band) * $size -and $rises[$count - 1] -le (1.0 + $rule.Band) * $size) {
      # A run goes on only from the record before, the same repeat's frame before.
      $follows = $i -gt 0 -and $common.Contains($i - 1) -and $Frames[$i - 1].Repeat -eq $Frames[$i].Repeat -and $Frames[$i - 1].Frame + 1 -eq $Frames[$i].Frame
      if ($follows) { $run++ } else { $runs++; $run = 1 }
      $longest = [math]::Max($longest, $run)
      [void]$common.Add($i)
      $sizes.Add($size)
    } elseif ($up -eq $count) { $unlike++ } elseif ($up -eq 1) { $one++; $alone[$upAt].Add($upBy) } elseif ($up -gt 1) { $some++ }
  }
  $out.Read = $read
  if ($read -lt $rule.MinFrames) { $out.Why = "$read frames read, fewer than the $($rule.MinFrames) a p99 needs to be more than its slowest frame"; return $out }
  $out.Common = $common.Count
  $out.Runs = $runs
  $out.LongestRun = $longest
  $out.OnePassUp = $one
  $out.SomePassesUp = $some
  $out.EveryPassUpUnlike = $unlike
  $byPass = [ordered]@{}
  for ($k = 0; $k -lt $count; $k++) {
    $alone[$k].Sort()
    $byPass[$names[$k]] = [pscustomobject][ordered]@{ Frames = $alone[$k].Count; MedianMs = $(if ($alone[$k].Count -gt 0) { Get-RankValue $alone[$k].ToArray() 0.5 } else { $null }) }
  }
  $out.OnePassUpBy = $byPass
  if ($null -ne $totalMedian) {
    $out.TotalUp = $totalRises.Count
    if ($totalRises.Count -gt 0) { $totalRises.Sort(); $out.TotalUpMedianMs = Get-RankValue $totalRises.ToArray() 0.5 }
  }
  if ($sizes.Count -gt 0) {
    $sizes.Sort()
    $out.MedianMs = Get-RankValue $sizes.ToArray() 0.5
    $out.LargestMs = $sizes[$sizes.Count - 1]
  }
  $none = [System.Collections.Generic.HashSet[int]]::new()
  $out.Lines = @(foreach ($row in $Rows) {
    if (-not $row.Over -or $row.Stat -ne 'p99' -or $row.Line -notlike 'gpu_ms.*') { continue }
    $median = $Rows | Where-Object { $_.Line -eq $row.Line -and $_.Stat -eq 'median' } | Select-Object -First 1
    if ($null -eq $median -or $median.Over) { continue }
    $pass = $row.Line.Substring('gpu_ms.'.Length)
    [pscustomobject][ordered]@{
      Line = $row.Line; Measured = $row.Measured; P99 = (Get-PassP99 $Frames $pass $none); Without = (Get-PassP99 $Frames $pass $common); Limit = $row.Limit
    }
  })
  return $out
}

# The block's words beside a verdict, a string a line: the frames, then each line's p99 without them.
function Format-CommonRise($Rise) {
  if ($null -eq $Rise) { return }
  $head = 'common rise (recorded, decides nothing)'
  if ($Rise.Why) { return "$($head): absent: $($Rise.Why)" }
  $said = if ($Rise.Common -eq 0) { 'no frame of {0:N0} has every pass up alike' -f $Rise.Read } else {
    '{0:N0} of {1:N0} frames ({2:N1}%) have every pass up alike, by {3:N3} ms at the median and {4:N3} at most, in {5:N0} runs, the longest {6:N0}' -f
      $Rise.Common, $Rise.Read, (100.0 * $Rise.Common / $Rise.Read), $Rise.MedianMs, $Rise.LargestMs, $Rise.Runs, $Rise.LongestRun
  }
  # The pass most often up alone, the first of two with as many; the block has every pass.
  $most = ''
  $frames = 0
  foreach ($name in $Rise.OnePassUpBy.Keys) {
    $by = $Rise.OnePassUpBy[$name]
    if ($by.Frames -gt $frames) { $frames = $by.Frames; $most = ' (most in {0}: {1:N0}, by {2:N3} ms at the median)' -f $name, $by.Frames, $by.MedianMs }
  }
  $total = if ($null -eq $Rise.TotalUp) { 'total not in the records' } elseif ($Rise.TotalUp -eq 0) { 'total up so on 0' } else {
    'total up so on {0:N0}, by {1:N3} ms at the median' -f $Rise.TotalUp, $Rise.TotalUpMedianMs
  }
  '{0}: {1}; of the rest, one pass alone up {2:N1} ms or more on {3:N0}{4}, several on {5:N0}, every pass by unlike amounts on {6:N0}; of all, {7}' -f
    $head, $said, $Rise.FloorMs, $Rise.OnePassUp, $most, $Rise.SomePassesUp, $Rise.EveryPassUpUnlike, $total
  if ($Rise.Common -eq 0) { return }
  $ms = { param($v) if ($null -eq $v) { '-' } else { '{0:N3}' -f [double]$v } }
  foreach ($l in @($Rise.Lines)) {
    '{0}: {1} p99 {2} ms would be {3} with those frames left out, limit {4}' -f $head, $l.Line, (& $ms $l.P99), (& $ms $l.Without), (& $ms $l.Limit)
  }
}

# The lines the tool prints for a block: Format-CommonRise's, or the one line saying they could not be
# made. The tool prints before it writes report.json, so a throw there would be a run with no report.
function Get-CommonRiseLines($Rise) {
  try { @(Format-CommonRise $Rise) }
  catch { "common rise (recorded, decides nothing): its words could not be made: $($_.Exception.Message)" }
}

<#
  One run's summary against its budget. Returns the run's verdict and a row per budgeted number:
    Verdict  'pass'       every number within its limit
             'over'       a number over its limit on a quiet machine: the gate fails
             'busy'       a number over its limit on a busy machine: inconclusive
             'device'     the summary was drawn on another adapter than the budget's: skipped
             'malformed'  the summary lacks a budgeted line: the gate fails
             'reconstructed'  the summary is not a native measurement (ADR-0064): refused before
                          any number of it is read, whatever it measured and on whatever adapter
             'nobaseline' the summary's session state is known and the run holds no budget for
                          it: compared with nothing, never with the other state's numbers (T161)
             'session'    the summary's session state is unknown, or changed during the flight:
                          compared with nothing
  `Session` is the summary's state (Get-SessionState) and `Compared` the baseline it was held to.
  `-Frames` (Read-FrameCpu) gives `Modes` (Get-CpuModes), which is said and never judged: the
  verdict and every row are what they are without it.
  `-Pin` (Set-FrameThreadPin) is the flight's frame thread's pin: one that was asked for and could
  not be applied, or did not hold, makes the flight inconclusive ('busy', fly it again) unless it is
  already over on a quiet machine, which a free flight is too; it never flies free silently.
  `-GpuShare` (Get-GpuShareSummary) is other programs' share sampled through the flight (T230):
  said in the machine state and kept in the result, and it changes no verdict and no row.
#>
function Test-FrameBudgetRun {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Budget, [Parameter(Mandatory)] $Run, [Parameter(Mandatory)] $Summary,
        [AllowEmptyCollection()] [double[]]$Frames = @(), $Pin = $null, $GpuShare = $null)
  $device = if ($Summary.PSObject.Properties['device']) { "$($Summary.device)" } else { '' }
  $session = Get-SessionState -Summary $Summary
  $refusal = Get-ReconstructionRefusal -Summary $Summary
  if ($refusal) {
    return [pscustomobject]@{
      Id = $Run.id; Verdict = 'reconstructed'; Device = $device; Session = $session; Compared = ''
      Quiet = $false; Rows = @(); Missing = @(); MachineState = $refusal
    }
  }
  $quiet = [bool]($Summary.PSObject.Properties['quiet'] -and $Summary.quiet)
  $state = Format-MachineState $Summary
  if ($device -ne $Budget.machine.device) {
    return [pscustomobject]@{ Id = $Run.id; Verdict = 'device'; Device = $device; Session = $session; Compared = ''; Quiet = $quiet; Rows = @(); Missing = @(); MachineState = $state }
  }
  # The session state before any number: a locked card and an unlocked one are two cards, so a
  # summary is held to its own state's set or to nothing (T161; bench.md, "Frame budgets").
  if ($session -in @('unknown', 'changed')) {
    $why = if ($session -eq 'changed') { 'the session was locked at one end of the flight and unlocked at the other, so it measured two cards' }
           else { 'the summary does not record whether the session was locked (machine_state.*.session_locked)' }
    return [pscustomobject]@{
      Id = $Run.id; Verdict = 'session'; Device = $device; Session = $session; Compared = ''; Quiet = $quiet; Rows = @(); Missing = @()
      MachineState = "$state; compared with nothing: $why; fly it again in one state"
    }
  }
  $set = Get-SessionBudget $Run $session
  if ($null -eq $set) {
    return [pscustomobject]@{
      Id = $Run.id; Verdict = 'nobaseline'; Device = $device; Session = $session; Compared = ''; Quiet = $quiet; Rows = @(); Missing = @()
      MachineState = "$state; compared with nothing: flown with the session $session and the run has no $session baseline (it holds: $(Format-RunSessions $Run)); fly it in a state it holds, or take a $session baseline with -Rebaseline -Reason ""<why>"" in this state"
    }
  }
  $rows = @()
  $over = $false
  $missing = @()
  foreach ($line in (Get-BudgetLines $set)) {
    foreach ($s in $script:Stats) {
      $t = $Budget.tolerance.($line.Kind).$s
      $b = [double]$line.Value.$s
      $limit = Get-FrameBudgetLimit $b ([double]$t.pct) ([double]$t.ms)
      $m = Get-MeasuredValue $Summary $line $s
      if ($null -eq $m) { $missing += "$($line.Name).$s"; continue }
      $isOver = $m -gt $limit
      $over = $over -or $isOver
      $rows += [pscustomobject]@{ Line = $line.Name; Stat = $s; Budget = $b; Measured = $m; Limit = $limit; Over = $isOver }
    }
  }
  $verdict = if ($missing.Count -gt 0) { 'malformed' }
             elseif (-not $over) { 'pass' }
             elseif ($quiet) { 'over' }
             else { 'busy' }
  if ($null -ne $Pin -and $Pin.Asked) {
    $state = "$state; $(Format-FramePin $Pin)"
    if (-not ($Pin.Applied -and $Pin.Held) -and $verdict -in @('pass', 'busy')) { $verdict = 'busy'; $state += ': inconclusive, fly it again' }
  }
  # Said beside the verdict and deciding nothing (T230): no verdict changes by the share.
  if ($null -ne $GpuShare) { $state = "$state; $(Format-GpuShare $GpuShare)" }
  return [pscustomobject]@{
    Id = $Run.id; Verdict = $verdict; Device = $device; Session = $session
    Compared = "the $session baseline of $($set.baseline.date)"; Quiet = $quiet; Rows = $rows; Missing = $missing
    MachineState = $state; Modes = (Get-CpuModes -Frames $Frames); GpuShare = $GpuShare
    Pin = $(if ($null -ne $Pin -and $Pin.Asked) { [pscustomobject]@{ Cpu = $Pin.Cpu; Thread = $Pin.Thread; Applied = $Pin.Applied; Held = $Pin.Held; Looks = $Pin.Looks; Why = $Pin.Why } } else { $null })
  }
}

<#
  **A busy flight judged by a pair** (roadmap T253; docs/subsystems/bench.md, "A busy flight judged
  by a pair"). A run over its budget on a busy machine is refused a verdict (busy, exit 4), and the
  remedy, a quiet machine, is one nobody can promise. A difference needs only a steady machine: the
  previous gated binary (tools/after-gate.ps1 -CopyTo keeps it and its hash) flown beside the tip in
  the order previous, tip, tip, previous (Get-PairOrder), the same run in the same minutes, and each
  line the tip is over its limit on compared side with side against the pair's floor, the budget
  file's `tolerance.pair.<gpu|cpu>.<median|p99>` ({ pct, ms }, measured as one binary against
  itself on a busy machine; a statistic with no floor is never held by a pair).

  The absolute budgets stay what a quiet flight is held to: a tip flight over on a quiet machine is
  `over` and red whatever the pair says, so a drift several merges long, each within the floor of
  the last, is caught by the next quiet flight and never hidden by a chain of pairs. Each flight's
  number is an upper bound, so a line under its limit in either tip flight is under it, and a run
  with no line over in both tip flights passes outright. For each line over in both:
    unpaired   the previous binary does not time it, or the floor holds no such statistic
    unsteady   the two previous flights, or the two tip flights, differ by more than the floor
    dearer     steady, and the tip's mean is over the previous one's by more than the floor
    within     steady, and not dearer
  Any line dearer makes the run `pair-over` (red, exit 1: a steady pair says the tip costs more);
  else any unsteady or unpaired leaves it `busy` (inconclusive, exit 4); else it is `paired`, which
  completes the run (exit 0). A pair that cannot be read at all (a previous flight refused, on
  another device or session, or a pin that did not hold on any of the four) is `busy`, saying why.
#>
$script:PairOrder = @(
  [pscustomobject]@{ Side = 'previous'; N = 1 }, [pscustomobject]@{ Side = 'tip'; N = 1 },
  [pscustomobject]@{ Side = 'tip'; N = 2 }, [pscustomobject]@{ Side = 'previous'; N = 2 })

# The four flights of a pair, in the order they fly: previous, tip, tip, previous.
function Get-PairOrder { return $script:PairOrder }

# Every flight a pair makes, in order: first one unjudged warm-up flight of the previous binary
# (`<id>.warmup-0.jsonl`, kept and never a side), then the four of Get-PairOrder. The kept binary has
# never run from its kept folder and the driver's own pipeline cache is per executable path, while
# the tip has flown in the same gate already; a cold first previous flight compiling in its judged
# frames (a specialization first met past the run's warm-up frames) would be slower and bias the pair
# toward a pass.
function Get-PairFlights {
  return @([pscustomobject]@{ Side = 'warmup'; N = 0; Exe = 'previous'; Judged = $false }) +
    @($script:PairOrder | ForEach-Object { [pscustomobject]@{ Side = $_.Side; N = $_.N; Exe = $_.Side; Judged = $true } })
}

# A pair flight's records: `<id>.<side>-<n>.jsonl` in the flight's directory.
function Get-PairJsonl([string]$Dir, [string]$Id, [string]$Side, [int]$N) { return (Join-Path $Dir "$Id.$Side-$N.jsonl") }

<#
  The previous gated binary a pair flies beside the tip: the folder tools/after-gate.ps1 -CopyTo
  wrote, with the record it keeps there, `kept.json` (New-KeptRecord): the commit and batch, the
  engine-view's SHA-256, and the budgets' state of the gate that kept it, with `pair_chains`, for
  each run that rests on a pair, how many gated binaries in a row, this one included, had that run
  completed by a pair rather than by a flight of its own (a run not named is at zero). A pair against
  a run whose chain has reached the budget file's `tolerance.pair.chain_most` is not read
  (Test-FrameBudgetPair -Chain): the run needs a flight that passes by itself, which resets its chain.
  A folder with no record, a record missing a field, one whose budgets were not green (a binary
  merged past an inconclusive or red step by hand is no reference), or whose engine-view is not the
  bytes the record names, is no previous binary: Ok is false and Why says so.
  The record also keeps the kept gate's occupancy column (T328), which only the occupancy pair reads
  (tools/gpu-pass-metrics.ps1, Invoke-OccupancyPair): OccupancyOk is false, and OccupancyWhy says
  why, when that column was red (a binary merged past an occupancy red by hand) or when the record
  keeps no column at all (one written before T328, which cannot say it was not red). A column that
  judged nothing (skipped, failed, no limits) or was inconclusive is not refused. The budgets' pair
  reads Ok alone and is unchanged.
#>
$script:KeptFormat = 'engine.kept-binary.v1'
# The engine-view of a folder of binaries, by its name on either system (`engine-view.exe` first),
# or '' when it has none.
function Find-KeptEngineView([string]$Dir) {
  foreach ($n in 'engine-view.exe', 'engine-view') {
    $p = Join-Path $Dir $n
    if (Test-Path -LiteralPath $p -PathType Leaf) { return $p }
  }
  return ''
}

function Read-KeptBinary {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Dir)
  $no = { param([string]$why) [pscustomobject]@{ Ok = $false; Why = $why; Exe = ''; Sha256 = ''; Commit = ''; Batch = ''; PairChains = @{}; Said = ''
                                                 OccupancyOk = $false; OccupancyState = ''; OccupancyWhy = $why } }
  $exe = Find-KeptEngineView -Dir $Dir
  if (-not $exe) { return (& $no "no engine-view in $Dir") }
  $file = Join-Path $Dir 'kept.json'
  if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return (& $no "no kept.json in $($Dir): tools/after-gate.ps1 -CopyTo records the binary it keeps, and a folder it did not record is not a previous gated binary") }
  try { $k = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json } catch { return (& $no "kept.json in $Dir does not read: $($_.Exception.Message)") }
  Set-StrictMode -Off
  if ($k.format -ne $script:KeptFormat -or -not $k.engine_view_sha256) { return (& $no "kept.json in $Dir is not $script:KeptFormat with an engine_view_sha256") }
  # Every field a pair rests on is there, or the record is no reference: a missing chain read as
  # zero would let a run that rests on pairs be paired again without end.
  if (-not $k.commit -or $null -eq $k.budgets -or $null -eq $k.budgets.PSObject.Properties['pair_chains'] -or $null -eq $k.budgets.PSObject.Properties['state']) {
    return (& $no "kept.json in $Dir lacks its commit or its budgets' state and pair_chains")
  }
  if ("$($k.budgets.state)" -ne 'green') { return (& $no "the binary kept in $Dir had budgets '$($k.budgets.state)', not green: only a binary whose budgets were decided green is a reference") }
  $sha = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
  if ($sha -ne "$($k.engine_view_sha256)".ToLowerInvariant()) { return (& $no "the engine-view in $Dir is $($sha.Substring(0, 16)), not the $("$($k.engine_view_sha256)".Substring(0, 16)) its kept.json names") }
  $chains = @{}
  if ($null -ne $k.budgets.pair_chains) { foreach ($p in $k.budgets.pair_chains.PSObject.Properties) { $chains["$($p.Name)"] = [int]$p.Value } }
  $commit = "$($k.commit)"
  $said = 'the gated binary of {0} ({1}), engine-view {2}' -f $commit.Substring(0, [math]::Min(12, $commit.Length)), $k.batch, $sha.Substring(0, 16)
  $resting = @($chains.Keys | Where-Object { $chains[$_] -gt 0 } | Sort-Object)
  if ($resting.Count) { $said += ", itself resting on pairs: $(@($resting | ForEach-Object { "$_ ($($chains[$_]) in a row)" }) -join ', ')" }
  # The occupancy pair's own reading (T328): the column's state as the kept gate's verdict held it.
  $occ = $k.PSObject.Properties['occupancy']
  $occState = if ($null -ne $occ -and $null -ne $occ.Value) { "$($occ.Value.state)" } else { '' }
  $occWhy = if ($null -eq $occ -or $null -eq $occ.Value) {
              "kept.json in $Dir records no occupancy column (written before T328): the occupancy pair takes only a binary whose column is known not to have been red; the next merge's tools/after-gate.ps1, run from the merged tree, writes a record that has one"
            } elseif ($occState -eq 'red') {
              "the binary kept in $Dir had its occupancy column red: a binary merged past an occupancy red is no reference for the occupancy pair"
            } else { '' }
  return [pscustomobject]@{ Ok = $true; Why = ''; Exe = $exe; Sha256 = $sha; Commit = $commit; Batch = "$($k.batch)"; PairChains = $chains; Said = $said
                            OccupancyOk = ($occWhy -eq ''); OccupancyState = $occState; OccupancyWhy = $occWhy }
}

# The record tools/after-gate.ps1 writes beside the binary it keeps (Read-KeptBinary reads it): the
# budgets' pair chains are the kept gate's (tools/gate.ps1, Complete-Budgets): a run completed by a
# pair is one more than its previous binary's, a run that passed by a flight of its own is not named
# (zero). A verdict that records none (a gate that paired nothing) keeps an empty map. The occupancy
# column (T328) is the verdict's `occupancy` record's `recorded` and `state` as they stand, or
# `not in the verdict` and no state when the verdict holds none (a gate before T260).
function New-KeptRecord {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Exe, [string]$Commit = '', [string]$Batch = '', [string]$Verdict = '', $Budgets = $null, $Occupancy = $null)
  Set-StrictMode -Off
  $rests = @(); $chains = [ordered]@{}; $state = ''
  if ($Budgets) {
    $state = "$($Budgets.state)"
    $rests = @($Budgets.rests_on | ForEach-Object { "$_" })
    $pc = if ($Budgets -is [Collections.IDictionary]) { $Budgets['pair_chains'] } else { $Budgets.pair_chains }
    if ($pc -is [Collections.IDictionary]) { foreach ($n in @($pc.Keys | Sort-Object)) { $chains["$n"] = [int]$pc[$n] } }
    elseif ($null -ne $pc) { foreach ($p in @($pc.PSObject.Properties | Sort-Object Name)) { $chains["$($p.Name)"] = [int]$p.Value } }
  }
  $occ = [ordered]@{ recorded = 'not in the verdict'; state = '' }
  if ($Occupancy) { $occ.recorded = "$($Occupancy.recorded)"; $occ.state = "$($Occupancy.state)" }
  return [ordered]@{
    format = $script:KeptFormat; commit = $Commit; batch = $Batch; verdict = $Verdict
    engine_view = (Split-Path -Leaf $Exe); engine_view_sha256 = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash.ToLowerInvariant()
    kept = (Get-Date).ToString('s', [Globalization.CultureInfo]::InvariantCulture)
    budgets = [ordered]@{ state = $state; rests_on = $rests; pair_chains = $chains }
    occupancy = $occ
  }
}

# The pair's floor for one kind (gpu, cpu) and statistic, or $null when the budget file holds none.
function Get-PairFloor($Budget, [string]$Kind, [string]$Stat) {
  if ($null -eq $Budget.tolerance.PSObject.Properties['pair'] -or $null -eq $Budget.tolerance.pair) { return $null }
  $k = $Budget.tolerance.pair.PSObject.Properties[$Kind]
  if ($null -eq $k -or $null -eq $k.Value) { return $null }
  $s = $k.Value.PSObject.Properties[$Stat]
  if ($null -eq $s -or $null -eq $s.Value) { return $null }
  return $s.Value
}

# One line of a pair: the two previous numbers and the two tip numbers against the floor.
function Get-PairLineState {
  [CmdletBinding()]
  param([double[]]$Previous, [double[]]$Tip, $Floor)
  if ($Previous.Count -ne 2 -or $Tip.Count -ne 2) {
    return [pscustomobject]@{ State = 'unpaired'; Difference = $null; Floor = $null }
  }
  $pm = ($Previous[0] + $Previous[1]) / 2.0
  $tm = ($Tip[0] + $Tip[1]) / 2.0
  # A statistic with no floor (a CPU median, any p99) is never held by a pair; its difference is
  # still said, as information for whoever decides the inconclusive run.
  if ($null -eq $Floor) { return [pscustomobject]@{ State = 'unpaired'; Difference = $tm - $pm; Floor = $null } }
  $f = $pm * [double]$Floor.pct / 100.0 + [double]$Floor.ms
  $d = $tm - $pm
  $steady = [math]::Abs($Previous[0] - $Previous[1]) -le $f -and [math]::Abs($Tip[0] - $Tip[1]) -le $f
  $state = if (-not $steady) { 'unsteady' } elseif ($d -gt $f) { 'dearer' } else { 'within' }
  return [pscustomobject]@{ State = $state; Difference = $d; Floor = $f }
}

<#
  A run flown as a pair: the two tip flights' results and summaries (Test-FrameBudgetRun over each)
  and the two previous flights' results and summaries, in flight order (previous-1, previous-2;
  tip-1, tip-2). Returns a result in Test-FrameBudgetRun's shape with `Pair` (the side-by-side rows
  and why the pair could not be read, when it could not) and `PairedAgainst` (-Against, said).
#>
function Test-FrameBudgetPair {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Budget, [Parameter(Mandatory)] $Run,
        [Parameter(Mandatory)] [object[]]$TipResults, [Parameter(Mandatory)] [object[]]$TipSummaries,
        [Parameter(Mandatory)] [AllowEmptyCollection()] [object[]]$PreviousResults,
        [Parameter(Mandatory)] [AllowEmptyCollection()] [object[]]$PreviousSummaries,
        [string]$Against = '', [int]$Chain = 0)
  $add = { param($res, $pair, [string]$note)
    $res | Add-Member -NotePropertyName Pair -NotePropertyValue $pair -Force
    $res | Add-Member -NotePropertyName PairedAgainst -NotePropertyValue $Against -Force
    if ($note) { $res.MachineState = "$($res.MachineState); $note" }
    $res }
  # A tip flight that measured nothing here, or not this state, is the run's verdict, as one would be.
  foreach ($v in @('reconstructed', 'malformed', 'device', 'session', 'nobaseline')) {
    $hit = @($TipResults | Where-Object { $_.Verdict -eq $v }) | Select-Object -First 1
    if ($hit) { return (& $add $hit $null '') }
  }
  # The absolute budgets are what a quiet flight is held to: a quiet over is red, whatever the pair.
  $quietOver = @($TipResults | Where-Object { $_.Verdict -eq 'over' }) | Select-Object -First 1
  if ($quietOver) { return (& $add $quietOver $null 'over on a quiet machine: the absolute budget holds, no pair is read') }
  $t1 = $TipResults[0]; $t2 = $TipResults[1]
  # Each flight's number is an upper bound: a line under its limit in either tip flight is under it.
  $rows = @()
  foreach ($row in $t1.Rows) {
    $other = @($t2.Rows | Where-Object { $_.Line -eq $row.Line -and $_.Stat -eq $row.Stat }) | Select-Object -First 1
    $m2 = if ($other) { [double]$other.Measured } else { [double]::PositiveInfinity }
    $both = $row.Over -and ($null -eq $other -or $other.Over)
    $rows += [pscustomobject]@{ Line = $row.Line; Stat = $row.Stat; Budget = $row.Budget; Measured = [math]::Min([double]$row.Measured, $m2); Limit = $row.Limit; Over = $both }
  }
  $res = $t1.PSObject.Copy()
  $res.Rows = $rows
  $overRows = @($rows | Where-Object { $_.Over })
  # A pin asked for and not held on any flight is no measurement (Set-FrameThreadPin).
  $unpinned = @(@($TipResults) + @($PreviousResults) | Where-Object { $null -ne $_.PSObject.Properties['Pin'] -and $null -ne $_.Pin -and -not ($_.Pin.Applied -and $_.Pin.Held) })
  if ($overRows.Count -eq 0 -and $unpinned.Count -eq 0) { $res.Verdict = 'pass'; return (& $add $res $null 'each line under its limit in a tip flight') }
  $why = ''
  if ($unpinned.Count -gt 0) { $why = 'a flight''s frame thread pin did not hold' }
  elseif ($t2.Device -ne $t1.Device -or $t2.Session -ne $t1.Session) { $why = 'the two tip flights differ in device or session state' }
  foreach ($p in $PreviousResults) {
    if ($why) { break }
    if ($p.Verdict -in @('reconstructed', 'malformed', 'failed')) { $why = "a previous flight is $($p.Verdict)" }
    elseif ($p.Device -ne $t1.Device) { $why = "a previous flight drew on $($p.Device)" }
    elseif ($p.Session -ne $t1.Session) { $why = "a previous flight's session was $($p.Session), the tip's $($t1.Session)" }
  }
  if ($why) { $res.Verdict = 'busy'; return (& $add $res ([pscustomobject]@{ Rows = @(); Why = $why }) "the pair is not read: $($why): inconclusive") }
  $set = Get-SessionBudget $Run $t1.Session
  $kinds = @{}
  foreach ($l in (Get-BudgetLines $set)) { $kinds[$l.Name] = $l }
  $pairRows = @()
  foreach ($row in $overRows) {
    $line = $kinds[$row.Line]
    $prev = @($PreviousSummaries | ForEach-Object { Get-MeasuredValue $_ $line $row.Stat } | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_ })
    $tip = @($TipSummaries | ForEach-Object { Get-MeasuredValue $_ $line $row.Stat } | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_ })
    $st = Get-PairLineState -Previous $prev -Tip $tip -Floor (Get-PairFloor $Budget $line.Kind $row.Stat)
    $pairRows += [pscustomobject]@{ Line = $row.Line; Stat = $row.Stat; Previous = $prev; Tip = $tip; Difference = $st.Difference; Floor = $st.Floor; State = $st.State }
  }
  $states = @($pairRows | ForEach-Object { $_.State })
  $res.Verdict = if ($states -contains 'dearer') { 'pair-over' } elseif ($states | Where-Object { $_ -ne 'within' }) { 'busy' } else { 'paired' }
  $note = switch ($res.Verdict) {
    'pair-over' { 'a steady pair says the tip costs more than the floor' }
    'busy' { 'the pair is unsteady or holds a line it cannot pair: inconclusive' }
    default { 'over only on a busy machine, and within the floor of the previous binary flown beside it' }
  }
  # A chain of pairs has an end: a previous binary whose run already rests on chain_most pairs in a
  # row is no reference for one more, or a line could creep a floor a merge with no flight of its own
  # ever judging it. The rows are still read (a dearer one is still red); a pass by the pair is not.
  # (A budget file with no pair floor pairs nothing, so its missing chain_most never decides.)
  $pairTol = $Budget.tolerance.PSObject.Properties['pair']
  $most = if ($null -ne $pairTol -and $null -ne $pairTol.Value -and $null -ne $pairTol.Value.PSObject.Properties['chain_most']) { [int]$pairTol.Value.chain_most } else { 0 }
  $why = ''
  if ($res.Verdict -eq 'paired' -and $Chain -ge [int]$most) {
    $res.Verdict = 'busy'
    $why = "the previous binary's run rests on $Chain pairs in a row, the chain's end (tolerance.pair.chain_most $most): the run needs a flight that passes by itself"
    $note = "not paired: $why; inconclusive"
  }
  return (& $add $res ([pscustomobject]@{ Rows = $pairRows; Why = $why; Chain = $Chain }) "$note$(if ($Against) { " ($Against)" })")
}

# The gate's exit code over every run's result: 5 when any run was not a native measurement
# (ADR-0064: nothing of such a gate is a verdict, so it wins over every other code); 1 when any run
# is over on a quiet machine, over by a steady pair, failed or is malformed; 6 when a run was compared with nothing because
# the run holds no budget for the session state it was flown in, or its state is unknown or changed
# during the flight (T161: fly it in a state the run holds, or take that state's baseline); 4 when
# the only overs were on a busy machine (measure again later); 3 when no run was drawn on the
# budget's machine at all; 0 otherwise.
function Get-FrameBudgetExitCode {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyCollection()] [object[]]$Results)
  $verdicts = @($Results | ForEach-Object { $_.Verdict })
  if ($verdicts | Where-Object { $_ -eq 'reconstructed' }) { return 5 }
  if ($verdicts | Where-Object { $_ -in @('over', 'pair-over', 'malformed', 'failed') }) { return 1 }
  if ($verdicts | Where-Object { $_ -in @('nobaseline', 'session') }) { return 6 }
  if ($verdicts | Where-Object { $_ -eq 'busy' }) { return 4 }
  if ($verdicts.Count -gt 0 -and -not ($verdicts | Where-Object { $_ -ne 'device' })) { return 3 }
  return 0
}

# One line for the machine's state around a run: what a reader needs beside a number.
function Format-MachineState($summary) {
  if (-not $summary.PSObject.Properties['machine_state'] -or $null -eq $summary.machine_state) { return 'not recorded' }
  $ms = $summary.machine_state
  $part = {
    param($s)
    if ($null -eq $s) { return '?' }
    $cpu = if ($null -ne $s.cpu_others_pct) { '{0:N1}% others' -f [double]$s.cpu_others_pct } else { 'cpu ?' }
    $gpu = if ($null -ne $s.gpu_util_pct) { 'GPU {0}%' -f $s.gpu_util_pct } else { 'GPU ?' }
    # An end sample read again once nvidia-smi's period had passed: the first reading was the
    # flight's own last frames, and saying so keeps the discount visible (bench.md, "The end
    # sample is read after the run's own work").
    if ($s.PSObject.Properties['gpu_own_tail_pct'] -and $null -ne $s.gpu_own_tail_pct) { $gpu += ' (own tail {0}%)' -f $s.gpu_own_tail_pct }
    "$cpu, $gpu"
  }
  $quiet = if ($summary.quiet) { 'quiet' } else { 'busy' }
  return '{0}, session {1} (start {2}; end {3})' -f $quiet, (Get-SessionState -Summary $summary), (& $part $ms.start), (& $part $ms.end)
}

function Format-FrameBudgetReport {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyCollection()] [object[]]$Results, $Budget)
  $out = @()
  # The card's watts beside each run's verdict (T257; bench.md, "The card's watts beside a flight"):
  # a column that is recorded and held to no limit, absent with its reason where nothing was read.
  $powered = @($Results | Where-Object { $_.PSObject.Properties['BoardPower'] })
  if ($powered.Count -gt 0) {
    $out += '| run | verdict | board W median | p10 | p90 | GPU util % median | samples | recorded, no limit |'
    $out += '|---|---|---|---|---|---|---|---|'
    foreach ($r in $powered) {
      $b = $r.BoardPower
      if ($null -eq $b -or $b.absent) {
        $why = if ($null -eq $b) { 'not sampled' } else { "absent: $($b.absent)" }
        $out += '| {0} | {1} | - | - | - | - | {2} | {3} |' -f $r.Id, $r.Verdict, $(if ($null -eq $b) { 0 } else { $b.count }), $why
      } else {
        $u = if ($null -ne $b.util_pct) { '{0:N0}' -f $b.util_pct.median } else { '-' }
        $out += '| {0} | {1} | {2:N1} | {3:N1} | {4:N1} | {5} | {6} | |' -f $r.Id, $r.Verdict, $b.watts.median, $b.watts.p10, $b.watts.p90, $u, $b.count
      }
    }
    $out += ''
  }
  foreach ($r in $Results) {
    $out += "## $($r.Id): $($r.Verdict)"
    $out += ''
    $out += "Device: $($r.Device). Machine: $($r.MachineState)."
    if ($r.PSObject.Properties['Compared'] -and $r.Compared) { $out += "Compared with $($r.Compared)." }
    if ($r.PSObject.Properties['Modes'] -and $null -ne $r.Modes) { $out += "$(Format-CpuModes $r.Modes)." }
    if ($r.Missing.Count -gt 0) { $out += "Missing from the summary: $($r.Missing -join ', ')." }
    if ($r.Rows.Count -gt 0) {
      $out += ''
      $out += '| line | stat | budget | limit | measured | |'
      $out += '|---|---|---|---|---|---|'
      foreach ($row in $r.Rows) {
        $mark = if ($row.Over) { '**over**' } else { '' }
        $out += '| {0} | {1} | {2:N3} | {3:N3} | {4:N3} | {5} |' -f $row.Line, $row.Stat, $row.Budget, $row.Limit, $row.Measured, $mark
      }
    }
    # A run flown as a pair (T253): each line the tip was over on, side by side with the previous binary.
    if ($r.PSObject.Properties['Pair'] -and $null -ne $r.Pair) {
      $out += ''
      if ($r.PSObject.Properties['PairedAgainst'] -and $r.PairedAgainst) { $out += "Paired against $($r.PairedAgainst)." }
      if ($r.Pair.Why) { $out += "The pair does not complete the run: $($r.Pair.Why)." }
      if (@($r.Pair.Rows).Count -gt 0) {
        $out += '| line | stat | previous 1 | previous 2 | tip 1 | tip 2 | tip - previous | floor | |'
        $out += '|---|---|---|---|---|---|---|---|---|'
        $num = { param($v) if ($null -eq $v) { '-' } else { ([double]$v).ToString('N3', [Globalization.CultureInfo]::InvariantCulture) } }
        foreach ($p in $r.Pair.Rows) {
          $out += '| {0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} |' -f $p.Line, $p.Stat, (& $num @($p.Previous)[0]), (& $num @($p.Previous)[1]),
            (& $num @($p.Tip)[0]), (& $num @($p.Tip)[1]), (& $num $p.Difference), (& $num $p.Floor), $p.State
        }
      }
    }
    $out += ''
  }
  return $out
}

<#
  A run's budget set from a summary, for the session state the summary was flown in: every GPU
  pass the summary timed (a median or a p99 of at least 0.001 ms) and the total, and the frame
  thread's cpu_ms, rounded to the microsecond; and the baseline record — who, when, why, from which
  commit, on which device, the session state and the machine's state. The other state's set is left
  as it was. It refuses a summary whose session state is unknown or changed during the flight: a
  number that belongs to neither card is a baseline for neither. The old numbers are in git's
  history of the file; the record says why they moved.
#>
function Set-FrameBudgetBaseline {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Run, [Parameter(Mandatory)] $Summary, [Parameter(Mandatory)] [string]$By,
        [Parameter(Mandatory)] [string]$Reason, [string]$Commit = '', [string]$Date = (Get-Date -Format 'yyyy-MM-dd'))
  if (-not $Reason.Trim()) { throw 'frame-budget: a re-baseline says why (-Reason)' }
  $refusal = Get-ReconstructionRefusal -Summary $Summary
  if ($refusal) { throw "frame-budget: a budget is never set from a summary that is $refusal" }
  $session = Get-SessionState -Summary $Summary
  if ($session -notin $script:Sessions) {
    throw "frame-budget: a budget is never set from a flight whose session state is $($session): it is a baseline for neither the locked card nor the unlocked one"
  }
  $gpu = [ordered]@{}
  foreach ($p in $Summary.gpu_ms.PSObject.Properties) {
    $median = [double]$p.Value.median
    $p99 = [double]$p.Value.p99
    if ($p.Name -eq 'total' -or $median -ge 0.001 -or $p99 -ge 0.001) {
      $gpu[$p.Name] = [ordered]@{ median = [math]::Round($median, 3); p99 = [math]::Round($p99, 3) }
    }
  }
  $cpu = [pscustomobject][ordered]@{ median = [math]::Round([double]$Summary.cpu_ms.median, 3); p99 = [math]::Round([double]$Summary.cpu_ms.p99, 3) }
  $baseline = [pscustomobject][ordered]@{
    date = $Date; by = $By; reason = $Reason; commit = $Commit; device = "$($Summary.device)"
    session = $session; quiet = [bool]$Summary.quiet; machine_state = (Format-MachineState $Summary)
    identity = "$($Summary.identity)"; frames = $Summary.frames; repeats = $Summary.repeats
  }
  $set = [pscustomobject][ordered]@{ gpu_ms = [pscustomobject]$gpu; cpu_ms = $cpu; baseline = $baseline }
  if ($null -eq $Run.PSObject.Properties['budgets'] -or $null -eq $Run.budgets) {
    if ($Run.PSObject.Properties['budgets']) { $Run.budgets = [pscustomobject]@{} } else { $Run | Add-Member -NotePropertyName budgets -NotePropertyValue ([pscustomobject]@{}) }
  }
  if ($Run.budgets.PSObject.Properties[$session]) { $Run.budgets.$session = $set } else { $Run.budgets | Add-Member -NotePropertyName $session -NotePropertyValue $set }
  return $Run
}

<#
  **The measurement rule** (ADR-0064; docs/subsystems/renderer.md, "Sampling over time: the
  measurement rule"): whether a summary or a frame record is a native measurement, and so a cost.
  It is not when its `reconstruction` block names a provider other than "off" or an internal size
  other than the output's, or when it carries `reconstructed` or has a null `gpu_ms`: any one of
  them refuses it, so a writer that forgot one is still refused. A line with no `reconstruction`
  block and a `gpu_ms` was written before the block existed and is native.
  Returns $null for a native measurement, else the sentence that says why not: every tool that
  reads a cost asks this first (tools/frame-budget.ps1, tools/flythrough.ps1).
#>
function Get-ReconstructionRefusal {
  [CmdletBinding()]
  param([Parameter(Mandatory)] $Summary)
  $block = if ($Summary.PSObject.Properties['reconstruction']) { $Summary.reconstruction } else { $null }
  if ($null -ne $block) {
    $provider = if ($block.PSObject.Properties['provider']) { "$($block.provider)" } else { 'off' }
    $sizes = '{0}x{1} -> {2}x{3}' -f $block.internal_width, $block.internal_height, $block.output_width, $block.output_height
    if ($provider -and $provider -ne 'off') { return "reconstructed ($provider, $sizes): not a native measurement, so not a cost (ADR-0064)" }
    if ([int64]$block.internal_width -ne [int64]$block.output_width -or [int64]$block.internal_height -ne [int64]$block.output_height) {
      return "reconstructed (off, $sizes): drawn below the output's size, so not a cost (ADR-0064)"
    }
  }
  if ($Summary.PSObject.Properties['reconstructed'] -and $null -ne $Summary.reconstructed) {
    return 'reconstructed: its times are under `reconstructed`, so it has no cost to read (ADR-0064)'
  }
  if ($Summary.PSObject.Properties['gpu_ms'] -and $null -eq $Summary.gpu_ms -and $null -ne $block) {
    return 'reconstructed: its `gpu_ms` is null, so it has no cost to read (ADR-0064)'
  }
  return $null
}

Export-ModuleMember -Function Read-FrameBudget, Assert-FrameBudget, Get-FrameBudgetArgs, Get-FrameBudgetLimit,
  Test-FrameBudgetRun, Get-FrameBudgetExitCode, Format-FrameBudgetReport, Set-FrameBudgetBaseline, Format-MachineState,
  Get-ReconstructionRefusal, Get-SessionState, Get-SessionBudget, Format-RunSessions,
  Read-FrameCpu, Get-CpuModes, Format-CpuModes, Get-FrameCpuChoice, Resolve-FrameCpu, Get-CpuCounts,
  Set-FrameThreadPin, Test-FrameThreadPin, Close-FrameThreadPin, Format-FramePin,
  Get-ThreadStart, Select-FrameThread, Test-ThreadGone, Add-FramePinLook,
  ConvertFrom-GpuEngineSamples, Read-GpuOthersShare, Get-GpuShareSummary, Format-GpuShare,
  Read-FramePasses, Get-CommonRise, Format-CommonRise, Get-CommonRiseLines,
  Get-PairOrder, Get-PairFlights, Get-PairJsonl, Find-KeptEngineView, Read-KeptBinary, New-KeptRecord, Get-PairFloor, Get-PairLineState, Test-FrameBudgetPair, Get-MeasuredValue, Get-BudgetLines
