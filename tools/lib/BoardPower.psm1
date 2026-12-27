<#
  The card's watts beside a flight (roadmap T257; docs/subsystems/bench.md, "The card's watts
  beside a flight").

  A sampler is `nvidia-smi --query-gpu=timestamp,power.draw,utilization.gpu,memory.used,clocks.sm,
  clocks.mem --format=csv,noheader,nounits -lms 250` started beside a run, writing into the run's own
  output folder, and stopped when the run is over. Its lines are reduced over the run's measured windows
  only (the summary's `measured`, version 24: one per repeat, the warm-up and the drain left out)
  to a median, a 10th and a 90th percentile and a count per field. Nothing elevated, no counter
  switch, no library: `nvidia-smi` reads the board without rights.

  The sampler is the starting tool's child and gone when the tool returns: the callers stop it in a
  `finally`, and on Windows it is also put in a job object that kills it when the job's last handle
  closes, which is when the tool's process ends however it ends (a killed tool included). The job's
  type is compiled before the sampler starts, and a sampler no job will hold is stopped at once and
  reported absent: never run unheld. On Linux there is no job object, and the `finally` alone holds
  it (a SIGKILLed tool orphans its sampler there; the budgets fly on Windows only).

  A sample counts from a window's start plus one second (the trailing average's length) to its end
  plus 250 ms, so a window reads its own frames and not the warm-up's or the load's.

  Where there is nothing to read the block is absent with a reason, never a zero: no `nvidia-smi`,
  no such card (`nvidia-smi` says so and exits), a field that reads `[N/A]`, no sample inside the
  windows, or a summary that carries no windows (an engine-view older than summary version 24).
  `ENGINE_BOARD_POWER_SMI` names another program to start in its place (a `.ps1` runs under pwsh),
  which is how the tests feed canned output; `ENGINE_BOARD_POWER=0` turns the sampler off.

  **The clocks beside the watts** (roadmap T275): the same line's last two columns, the SM and the
  memory clock in MHz, reduced over the same samples into `sm_clock_mhz` and `memory_clock_mhz`, so a
  session in which the card runs slower can be told from a pass that does. They are queried only,
  never set, and decide nothing. `absent` stays the watts' own; `clocks_absent` is the clocks' reason
  when either was not read, the block's reason when nothing was. The columns come last, so a file
  kept from before them (four columns) is read as it was, its clocks absent.

  **The link beside the watts** (roadmap R227; bench.md, the same section): a second sampler, held in
  the same job object and reduced the same way, runs only when `ENGINE_BOARD_LINK=1` asks for it
  (and not under `ENGINE_BOARD_POWER=0`, which turns both off). It reads
  `nvidia-smi dmon -s t -o DT -d 1`, whose `rxpci` and `txpci` are what the card receives from and
  sends to the machine over PCIe, in MB/s, one reading a second. How long the driver averages a
  reading over is not known here, so the median over a long flight is what is read, never one
  sample. It only reads, and needs nothing elevated and no counter switch.

  It ends by its own count and is never ended by the tool on the ordinary path: the held child is a
  loop of short counted rounds (`-c 5`) which writes each finished round into the run's file and
  leaves when the stop file (`<Path>.stop`) is there. A stop writes that file and waits, so it takes
  up to a round, about five seconds, and the file holds whole rounds: a program that keeps its lines
  back until it ends loses none. Between two rounds a second may go unread. It is a second process
  beside a flight, so a flight whose times are the result is flown without it.
#>

$script:Fields = @('watts', 'util_pct', 'memory_mib', 'sm_clock_mhz', 'memory_clock_mhz')
# How a measured window is read against a one-second trailing average (Get-BoardPowerWindow).
$script:LeadMs = 1000
$script:TailMs = 250
# The link's rounds: readings a round, one a second, and how long a stop waits for the round under
# way before it ends the child itself.
$script:LinkRoundCount = 5
$script:LinkStopWaitMs = 30000

function Initialize-BoardPowerJobApi {
  if ('EngineBoardPower.Job' -as [type]) { return }
  Add-Type -Namespace EngineBoardPower -Name Job -MemberDefinition @'
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
public struct BasicLimit { public long PerProcessUserTimeLimit; public long PerJobUserTimeLimit; public uint LimitFlags; public UIntPtr MinimumWorkingSetSize; public UIntPtr MaximumWorkingSetSize; public uint ActiveProcessLimit; public UIntPtr Affinity; public uint PriorityClass; public uint SchedulingClass; }
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
public struct IoCounters { public ulong a, b, c, d, e, f; }
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
public struct ExtendedLimit { public BasicLimit Basic; public IoCounters Io; public UIntPtr ProcessMemoryLimit; public UIntPtr JobMemoryLimit; public UIntPtr PeakProcessMemoryUsed; public UIntPtr PeakJobMemoryUsed; }
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr CreateJobObject(IntPtr attributes, string name);
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)] public static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref ExtendedLimit info, uint length);
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)] public static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)] public static extern bool CloseHandle(IntPtr handle);
public static IntPtr KillOnClose(IntPtr process) {
  IntPtr job = CreateJobObject(IntPtr.Zero, null);
  if (job == IntPtr.Zero) return IntPtr.Zero;
  ExtendedLimit info = new ExtendedLimit();
  info.Basic.LimitFlags = 0x2000;  // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
  bool ok = SetInformationJobObject(job, 9, ref info, (uint)System.Runtime.InteropServices.Marshal.SizeOf(typeof(ExtendedLimit))) && AssignProcessToJobObject(job, process);
  if (!ok) { CloseHandle(job); return IntPtr.Zero; }
  return job;
}
'@
}

# The program a sampler starts: ENGINE_BOARD_POWER_SMI, else nvidia-smi on the PATH. $null when
# there is none.
function Resolve-BoardPowerCommand {
  if ($env:ENGINE_BOARD_POWER_SMI) {
    $p = $env:ENGINE_BOARD_POWER_SMI
    if (-not (Test-Path -LiteralPath $p)) { return $null }
    if ($p -like '*.ps1') {
      $pwsh = (Get-Process -Id $PID).Path
      return [pscustomobject]@{ File = $pwsh; Prefix = @('-NoProfile', '-File', $p) }
    }
    return [pscustomobject]@{ File = $p; Prefix = @() }
  }
  $smi = Get-Command nvidia-smi -ErrorAction SilentlyContinue
  if (-not $smi) { return $null }
  return [pscustomobject]@{ File = $smi.Source; Prefix = @() }
}

<#
  Starts a sampler writing to `Path` (stdout) and `Path`.err (stderr). Returns the sampler:
  Process, Path, Job, Absent (a reason when nothing was started). Stop it with
  Stop-BoardPowerSampler, in a `finally`.
#>
function Start-BoardPowerSampler {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path, [int]$IntervalMs = 250)
  # One GPU, the first: nvidia-smi prints a line per GPU per tick, and a second card's lines would
  # be mixed into the first's median.
  return Start-SmiSampler -Path $Path -Arguments @('--query-gpu=timestamp,power.draw,utilization.gpu,memory.used,clocks.sm,clocks.mem',
                                                   '--format=csv,noheader,nounits', '-i', '0', '-lms', "$IntervalMs")
}

<#
  The link's sampler (R227), a reading a second to `Path`: the same object as
  Start-BoardPowerSampler's and stopped by the same Stop-BoardPowerSampler, which waits for the round
  under way. $null, and nothing started, unless ENGINE_BOARD_LINK=1 asks for it.
#>
function Start-BoardLinkSampler {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  if ($env:ENGINE_BOARD_LINK -ne '1') { return $null }
  # Whole, because the child writes the file itself and not through a redirection made here.
  $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
  $quote = { param([string]$text) "'" + ($text -replace "'", "''") + "'" }
  $loop = "Import-Module $(& $quote $PSCommandPath); Invoke-BoardLinkRounds -Path $(& $quote $full) -Owner $PID; exit 0"
  return Start-SmiSampler -Path $full -Arguments @('-NoProfile', '-NonInteractive', '-Command', $loop) -Rounds
}

<#
  The link sampler's child: rounds of `dmon -c 5`, each written into `Path` once it has ended, until
  `<Path>.stop` is there. It leaves by itself in every case: at the stop file, when the process
  `Owner` is gone (Linux has no job object), and after a round that failed or said nothing (no card),
  whose words are kept for the reason. The program is resolved as the watts' is, the environment
  being the starting tool's.
#>
function Invoke-BoardLinkRounds {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path, [Parameter(Mandatory)] [int]$Owner)
  $cmd = Resolve-BoardPowerCommand
  if ($null -eq $cmd) { return }
  $argv = @($cmd.Prefix) + @('dmon', '-s', 't', '-o', 'DT', '-d', '1', '-c', "$script:LinkRoundCount", '-i', '0')
  while (-not (Test-Path -LiteralPath "$Path.stop") -and (Get-Process -Id $Owner -ErrorAction SilentlyContinue)) {
    $round = @(& $cmd.File @argv | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    if ($round.Count -gt 0) { [IO.File]::AppendAllLines($Path, [string[]]$round) }
    if ($code -ne 0 -or $round.Count -eq 0) { break }
  }
}

# nvidia-smi with `Arguments`, its output into `Path`, held by a job object: the watts' sampler. With
# `Rounds` it is this PowerShell with them, the link's loop, which writes `Path` itself.
function Start-SmiSampler([string]$Path, [string[]]$Arguments, [switch]$Rounds) {
  # The local offset nvidia-smi's stamps are written in, taken once as the sampler starts and kept
  # beside the samples (`<Path>.offset`, minutes), so a stamp in the hour a clock falls back is not
  # read an hour off (a flight never spans an offset change in a way that matters). `Stop` is the
  # file whose presence asks a loop of rounds to leave, empty for a sampler that has to be ended.
  $sampler = [pscustomobject]@{ Process = $null; Path = $Path; Job = [IntPtr]::Zero; Absent = ''; Offset = [DateTimeOffset]::Now.Offset; Stop = '' }
  if ($env:ENGINE_BOARD_POWER -eq '0') { $sampler.Absent = 'the sampler is off (ENGINE_BOARD_POWER=0)'; return $sampler }
  $cmd = Resolve-BoardPowerCommand
  if ($null -eq $cmd) { $sampler.Absent = 'no nvidia-smi on this machine'; return $sampler }
  $stdout = $Path
  if ($Rounds) {
    $cmd = [pscustomobject]@{ File = (Get-Process -Id $PID).Path; Prefix = @() }
    $sampler.Stop = "$Path.stop"
    $stdout = "$Path.out"
  }
  $isWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
  # The job API is compiled before the process exists, so what lies between the start and the job
  # is a few calls and not the compile's second: a tool that dies there orphans nothing that never
  # ends (an escaped `nvidia-smi -lms` holds its caller's inherited pipe for ever).
  if ($isWin) {
    try { Initialize-BoardPowerJobApi } catch {
      $sampler.Absent = "the sampler could not be held in a job object (the job API did not compile: $($_.Exception.Message)), so none was started"
      return $sampler
    }
  }
  $argv = @($cmd.Prefix) + @($Arguments)
  $quoted = @($argv | ForEach-Object { '"' + ("$_" -replace '"', '\"') + '"' })
  try {
    Set-Content -LiteralPath "$Path.offset" -Value ([int]$sampler.Offset.TotalMinutes)
    if ($Rounds) {  # what an earlier run left would stop the loop at once, or be read as this run's
      Remove-Item -LiteralPath $sampler.Stop -Force -ErrorAction SilentlyContinue
      [IO.File]::WriteAllText($Path, '')
    }
    $sampler.Process = Start-Process -FilePath $cmd.File -ArgumentList $quoted -PassThru -NoNewWindow `
      -RedirectStandardOutput $stdout -RedirectStandardError "$Path.err"
    $null = $sampler.Process.Handle  # kept, so the exit code is there after the exit
  } catch {
    $sampler.Absent = "nvidia-smi did not start: $($_.Exception.Message)"
    return $sampler
  }
  if ($isWin) {
    $job = [IntPtr]::Zero
    # ENGINE_BOARD_POWER_TEST_NO_JOB=1 stands in for a job the system refused (the tests' hook).
    if ($env:ENGINE_BOARD_POWER_TEST_NO_JOB -ne '1') {
      try { $job = [EngineBoardPower.Job]::KillOnClose($sampler.Process.Handle) } catch { $job = [IntPtr]::Zero }
    }
    if ($job -eq [IntPtr]::Zero) {
      # Never run unheld: a sampler nothing would take with the tool is stopped at once, and said.
      Stop-BoardPowerSampler $sampler
      $sampler.Absent = 'the sampler could not be held in a job object, so it was stopped at once'
      return $sampler
    }
    $sampler.Job = $job
  }
  return $sampler
}

# Stops a sampler and waits for it to be gone. Safe to call twice and on an absent one. A loop of
# rounds is asked to leave by its stop file and waited for, a round at most; only one that has not
# left by the bound is ended here, as the watts' sampler, which has no count of its own, always is.
function Stop-BoardPowerSampler {
  [CmdletBinding()]
  param($Sampler)
  if ($null -eq $Sampler) { return }
  $p = $Sampler.Process
  if ($null -ne $p) {
    if ($Sampler.Stop) {
      try {
        if (-not $p.HasExited) {
          [IO.File]::WriteAllText($Sampler.Stop, '')
          $null = $p.WaitForExit($script:LinkStopWaitMs)
        }
      } catch { }
    }
    try { if (-not $p.HasExited) { $p.Kill() } } catch { }
    try { $null = $p.WaitForExit(10000) } catch { }
    if ($Sampler.Stop) {
      Remove-Item -LiteralPath $Sampler.Stop, "$($Sampler.Path).out" -Force -ErrorAction SilentlyContinue
    }
  }
  if ($Sampler.Job -ne [IntPtr]::Zero) {
    try { [void][EngineBoardPower.Job]::CloseHandle($Sampler.Job) } catch { }
    $Sampler.Job = [IntPtr]::Zero
  }
}

# One nvidia-smi line's number, or $null for `[N/A]`, `[Not Supported]` and anything else that is
# not one.
function ConvertFrom-SmiNumber([string]$text) {
  $v = 0.0
  if ([double]::TryParse($text.Trim(), [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$v)) { return $v }
  return $null
}

<#
  The sampler's lines as samples: UnixMs (nvidia-smi's local-time stamp on the wall clock), and
  watts, util_pct, memory_mib, sm_clock_mhz, memory_clock_mhz ($null where the field read `[N/A]`: a
  column with no number keeps its place, so the others are read as they stand; what a clock's column
  said is kept as sm_clock_text and memory_clock_text, for the reason). A line has six columns, or
  four in a file kept from before the clocks were sampled (`clock_columns` false, both clocks $null);
  a file's first sample says which. In a file of six a line of four or five is one the sampler's stop
  cut before its last column: what it lost is its end, so its watts, share and memory are read as ever
  and both its clocks are $null, since the last figure of a cut line may be a part of one. A line of
  any other width is no sample.
  **The known limit**: a line cut inside its last column still has all six, so the cut is not seen; its
  watts and SM clock are whole, and what is left of the last figure is read as the memory clock (1400
  of 14001; $null where nothing is left). A line cut inside its fourth gives a part of the memory in
  use, as the last column of a four-column file always has. The stop can cut only a file's last line,
  and either figure is recorded and read by no verdict.
  Lines that are not samples ("No devices were found", an error) are returned as `Said`, the first of
  them, for the reason.
#>
function Read-BoardPowerSamples {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyCollection()] [AllowEmptyString()] [string[]]$Lines,
        [Nullable[int]]$OffsetMinutes = $null)
  $samples = New-Object System.Collections.Generic.List[object]
  $said = ''
  # With the sampler's one offset every stamp is read in it; without (a file kept with no
  # `.offset` beside it) each stamp is read as this machine's local time.
  $style = if ($null -ne $OffsetMinutes) { [Globalization.DateTimeStyles]::None } else { [Globalization.DateTimeStyles]::AssumeLocal }
  $width = 0  # the file's columns, as its first sample has them
  foreach ($line in $Lines) {
    if (-not $line -or -not $line.Trim()) { continue }
    $parts = @($line -split ',')
    $at = [datetime]::MinValue
    $fits = if ($width -eq 6) { $parts.Count -ge 4 -and $parts.Count -le 6 }
            elseif ($width -eq 4) { $parts.Count -eq 4 }
            else { $parts.Count -eq 4 -or $parts.Count -eq 6 }
    if ($fits -and [datetime]::TryParseExact($parts[0].Trim(), 'yyyy/MM/dd HH:mm:ss.fff',
          [Globalization.CultureInfo]::InvariantCulture, $style, [ref]$at)) {
      if ($width -eq 0) { $width = $parts.Count }
      $clocks = $parts.Count -eq 6
      $stamp = if ($null -ne $OffsetMinutes) {
        [DateTimeOffset]::new([datetime]::SpecifyKind($at, [DateTimeKind]::Unspecified), [TimeSpan]::FromMinutes([int]$OffsetMinutes))
      } else { [DateTimeOffset]$at }
      $samples.Add([pscustomobject]@{
        UnixMs = $stamp.ToUnixTimeMilliseconds()
        watts = ConvertFrom-SmiNumber $parts[1]
        util_pct = ConvertFrom-SmiNumber $parts[2]
        memory_mib = ConvertFrom-SmiNumber $parts[3]
        sm_clock_mhz = if ($clocks) { ConvertFrom-SmiNumber $parts[4] } else { $null }
        memory_clock_mhz = if ($clocks) { ConvertFrom-SmiNumber $parts[5] } else { $null }
        sm_clock_text = if ($clocks) { $parts[4].Trim() } else { $null }
        memory_clock_text = if ($clocks) { $parts[5].Trim() } else { $null }
        clock_columns = $width -eq 6
      })
    } elseif (-not $said) { $said = $line.Trim() }
  }
  return [pscustomobject]@{ Samples = [object[]]$samples.ToArray(); Said = $said }
}

# The k-th percentile (0..100) of a sorted list, interpolated between the closest ranks as
# renderer::percentiles does.
function Get-BoardPercentile([double[]]$sorted, [double]$k) {
  if ($sorted.Count -eq 0) { return 0.0 }
  $rank = ($k / 100.0) * ($sorted.Count - 1)
  $lo = [math]::Floor($rank); $hi = [math]::Ceiling($rank)
  return $sorted[$lo] + ($sorted[$hi] - $sorted[$lo]) * ($rank - $lo)
}

<#
  The block a summary carries: the samples inside any of `Windows` (objects with start_unix_ms and
  end_unix_ms, both ends included), reduced per field to median, p10, p90 and count. Returns
  { count, watts, util_pct, memory_mib, absent, instrument, sm_clock_mhz, memory_clock_mhz,
  clocks_absent }; `absent` is '' when the watts were read and a reason when they were not (the other
  fields may still be there), and `clocks_absent` is the same for the two clocks: '' when both were
  read, else which was not and the text its column held. A field is reduced over the samples that
  have it, and its own `count` says how many: fewer than the block's where some lines had none.
#>
function Get-BoardPowerWindow {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyCollection()] [object[]]$Samples, [AllowEmptyCollection()] [object[]]$Windows = @(),
        [string]$Said = '', [string]$Absent = '')
  $block = [ordered]@{ count = 0; watts = $null; util_pct = $null; memory_mib = $null; absent = ''
                       instrument = 'nvidia-smi power.draw (the board; a 1 s average on Ampere and newer)'
                       sm_clock_mhz = $null; memory_clock_mhz = $null; clocks_absent = '' }
  # Nothing was read: one reason, the watts' and the clocks'.
  $nothing = { param([string]$why) $block.absent = $why; $block.clocks_absent = $why; [pscustomobject]$block }
  if ($Absent) { return (& $nothing $Absent) }
  if (@($Windows).Count -eq 0) { return (& $nothing 'the summary carries no measured window (engine-view before summary version 24, or no timed pass)') }
  if (@($Samples).Count -eq 0) {
    return (& $nothing $(if ($Said) { "nvidia-smi said: $Said" } else { 'nvidia-smi wrote no sample' }))
  }
  # power.draw is a trailing one-second average on Ampere and newer, so a window's first second
  # still carries the warm-up's (or the load's idle) watts, and its last frames are on the card
  # after it closes: a sample counts from `start + LeadMs` to `end + TailMs`. A window shorter than
  # the average has no sample of its own frames alone. The clocks are reduced over these same samples,
  # so that a clock and a watt of one block are of the same instants.
  $usable = @($Windows | Where-Object { ([long]$_.end_unix_ms - [long]$_.start_unix_ms) -ge $script:LeadMs })
  if ($usable.Count -eq 0) { return (& $nothing "every measured window is shorter than the average ($($script:LeadMs) ms)") }
  $inside = @($Samples | Where-Object {
      $t = $_.UnixMs
      @($usable | Where-Object { $t -ge ([long]$_.start_unix_ms + $script:LeadMs) -and $t -le ([long]$_.end_unix_ms + $script:TailMs) }).Count -gt 0 })
  $block.count = $inside.Count
  if ($inside.Count -eq 0) { return (& $nothing "no sample inside the measured frames ($(@($Samples).Count) outside them)") }
  foreach ($f in $script:Fields) {
    $values = @($inside | ForEach-Object { $_.$f } | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_ })
    if ($values.Count -eq 0) { continue }
    $sorted = [double[]]@($values | Sort-Object)
    $block[$f] = [pscustomobject]@{
      median = [math]::Round((Get-BoardPercentile $sorted 50), 2)
      p10 = [math]::Round((Get-BoardPercentile $sorted 10), 2)
      p90 = [math]::Round((Get-BoardPercentile $sorted 90), 2)
      count = $values.Count
    }
  }
  if ($null -eq $block.watts) { $block.absent = 'power.draw reads [N/A] on this card' }
  $whole = @($inside | Where-Object { $null -ne $_.sm_clock_text })  # the lines not cut short of their clocks
  if (@($inside | Where-Object { $_.clock_columns }).Count -eq 0) {
    $block.clocks_absent = 'the samples hold no clock columns (a file kept from before the clocks were sampled)'
  } elseif ($whole.Count -eq 0) {
    $block.clocks_absent = 'every line inside the measured frames is cut short of its clock columns'
  } else {
    # A clock no line gave a number for: the first line's own text, `[N/A]` or whatever it was.
    $silent = @()
    if ($null -eq $block.sm_clock_mhz) { $silent += "clocks.sm reads $(if ($whole[0].sm_clock_text) { $whole[0].sm_clock_text } else { 'nothing' })" }
    if ($null -eq $block.memory_clock_mhz) { $silent += "clocks.mem reads $(if ($whole[0].memory_clock_text) { $whole[0].memory_clock_text } else { 'nothing' })" }
    if ($silent.Count -gt 0) { $block.clocks_absent = "$($silent -join ' and ') on this card" }
  }
  return [pscustomobject]$block
}

<#
  A stopped sampler's file reduced over a summary's windows: the one call the flight tools make.
  `Sampler` may be $null (a re-reading), in which case `Path` names the kept file.
#>
function Get-BoardPower {
  [CmdletBinding()]
  param($Sampler, [string]$Path = '', $Summary)
  if ($null -ne $Sampler -and $Sampler.Absent) { return Get-BoardPowerWindow -Samples @() -Absent $Sampler.Absent }
  if ($null -ne $Sampler) { $Path = $Sampler.Path }
  if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return Get-BoardPowerWindow -Samples @() -Absent 'no sampler file beside the run' }
  $kept = Read-SamplerFile $Path
  $read = Read-BoardPowerSamples -Lines $kept.Lines -OffsetMinutes $kept.Offset
  return Get-BoardPowerWindow -Samples $read.Samples -Windows (Get-MeasuredWindows $Summary) -Said $read.Said
}

# What a sampler left: its lines with what it said on stderr behind them, and the offset its stamps
# were written in ($null with no `.offset` beside the file).
function Read-SamplerFile([string]$Path) {
  $lines = @(Get-Content -LiteralPath $Path -ErrorAction SilentlyContinue)
  if (Test-Path -LiteralPath "$Path.err") { $lines += @(Get-Content -LiteralPath "$Path.err" -ErrorAction SilentlyContinue) }
  $offset = $null
  if (Test-Path -LiteralPath "$Path.offset") {
    $o = 0
    if ([int]::TryParse("$(Get-Content -LiteralPath "$Path.offset" -TotalCount 1)".Trim(), [ref]$o)) { $offset = $o }
  }
  return [pscustomobject]@{ Lines = [string[]]@($lines | ForEach-Object { "$_" }); Offset = $offset }
}

# A summary's measured windows, an empty list where it has none.
function Get-MeasuredWindows($Summary) {
  if ($null -ne $Summary -and $Summary.PSObject.Properties['measured'] -and $null -ne $Summary.measured) { return , @($Summary.measured) }
  return , @()
}

<#
  `nvidia-smi dmon -s t -o DT`'s lines as samples: UnixMs (the stamp, whole seconds of local time)
  and rx_mb_s, tx_mb_s ($null where a column reads `-`). The columns are found by the header's
  names, never by their place: dmon prints its two header lines again every so many rows, and a
  driver that adds a column moves the others. A line that is neither is `Said`, as above.
#>
function Read-BoardLinkSamples {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyCollection()] [AllowEmptyString()] [string[]]$Lines,
        [Nullable[int]]$OffsetMinutes = $null)
  $samples = New-Object System.Collections.Generic.List[object]
  $said = ''
  $head = @()
  $style = if ($null -ne $OffsetMinutes) { [Globalization.DateTimeStyles]::None } else { [Globalization.DateTimeStyles]::AssumeLocal }
  foreach ($line in $Lines) {
    if (-not $line -or -not $line.Trim()) { continue }
    $parts = @(($line.Trim() -replace '^#\s*', '') -split '\s+')
    if ($line.TrimStart().StartsWith('#')) {
      if ($parts -contains 'rxpci' -and $parts -contains 'txpci') { $head = $parts }  # not the units' line
      continue
    }
    $at = [datetime]::MinValue
    if ($head.Count -gt 0 -and $parts.Count -eq $head.Count -and
        [datetime]::TryParseExact("$($parts[0]) $($parts[1])", 'yyyyMMdd HH:mm:ss',
          [Globalization.CultureInfo]::InvariantCulture, $style, [ref]$at)) {
      $stamp = if ($null -ne $OffsetMinutes) {
        [DateTimeOffset]::new([datetime]::SpecifyKind($at, [DateTimeKind]::Unspecified), [TimeSpan]::FromMinutes([int]$OffsetMinutes))
      } else { [DateTimeOffset]$at }
      $samples.Add([pscustomobject]@{
        UnixMs = $stamp.ToUnixTimeMilliseconds()
        rx_mb_s = ConvertFrom-SmiNumber $parts[[array]::IndexOf($head, 'rxpci')]
        tx_mb_s = ConvertFrom-SmiNumber $parts[[array]::IndexOf($head, 'txpci')]
      })
    } elseif (-not $said) { $said = $line.Trim() }
  }
  return [pscustomobject]@{ Samples = [object[]]$samples.ToArray(); Said = $said }
}

<#
  The link over the measured windows: { count, rx_mb_s, tx_mb_s, absent, instrument }, each rate its
  median, p10, p90 and count, as Get-BoardPowerWindow's fields are. A stamp is a whole second and
  the sample was taken somewhere in it, so one counts when its whole second lies in a window. How
  long the driver averages a reading over is not known here, so a window's first sample may carry
  some of what came before it: read the median over a long flight, never one sample.
#>
function Get-BoardLinkWindow {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyCollection()] [object[]]$Samples, [AllowEmptyCollection()] [object[]]$Windows = @(),
        [string]$Said = '', [string]$Absent = '')
  $block = [ordered]@{ count = 0; rx_mb_s = $null; tx_mb_s = $null; absent = ''
                       instrument = 'nvidia-smi dmon rxpci/txpci (the PCIe link, the card''s side; one reading a second, its averaging period not known)' }
  if ($Absent) { $block.absent = $Absent; return [pscustomobject]$block }
  if (@($Windows).Count -eq 0) { $block.absent = 'the summary carries no measured window'; return [pscustomobject]$block }
  if (@($Samples).Count -eq 0) {
    $block.absent = if ($Said) { "nvidia-smi said: $Said" } else { 'nvidia-smi wrote no sample' }
    return [pscustomobject]$block
  }
  $inside = @($Samples | Where-Object {
      $t = $_.UnixMs
      @($Windows | Where-Object { $t -ge [long]$_.start_unix_ms -and ($t + 1000) -le [long]$_.end_unix_ms }).Count -gt 0 })
  $block.count = $inside.Count
  if ($inside.Count -eq 0) { $block.absent = "no sample inside the measured frames ($(@($Samples).Count) outside them)"; return [pscustomobject]$block }
  foreach ($f in @('rx_mb_s', 'tx_mb_s')) {
    $values = @($inside | ForEach-Object { $_.$f } | Where-Object { $null -ne $_ } | ForEach-Object { [double]$_ })
    if ($values.Count -eq 0) { continue }
    $sorted = [double[]]@($values | Sort-Object)
    $block[$f] = [pscustomobject]@{
      median = [math]::Round((Get-BoardPercentile $sorted 50), 2)
      p10 = [math]::Round((Get-BoardPercentile $sorted 10), 2)
      p90 = [math]::Round((Get-BoardPercentile $sorted 90), 2)
      count = $values.Count
    }
  }
  if ($null -eq $block.rx_mb_s -or $null -eq $block.tx_mb_s) { $block.absent = 'dmon reads no PCIe rate on this card' }
  return [pscustomobject]$block
}

# A stopped link sampler's file over a summary's windows, as Get-BoardPower is for the watts.
function Get-BoardLink {
  [CmdletBinding()]
  param($Sampler, [string]$Path = '', $Summary)
  if ($null -ne $Sampler -and $Sampler.Absent) { return Get-BoardLinkWindow -Samples @() -Absent $Sampler.Absent }
  if ($null -ne $Sampler) { $Path = $Sampler.Path }
  if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return Get-BoardLinkWindow -Samples @() -Absent 'no link sampler file beside the run' }
  $kept = Read-SamplerFile $Path
  $read = Read-BoardLinkSamples -Lines $kept.Lines -OffsetMinutes $kept.Offset
  return Get-BoardLinkWindow -Samples $read.Samples -Windows (Get-MeasuredWindows $Summary) -Said $read.Said
}

# "to the card 1,180 MB/s (1,050-1,310), from it 971 (840-1,090), n 57" or "absent: <reason>".
function Format-BoardLink($Block) {
  if ($null -eq $Block) { return 'not sampled' }
  if ($Block.absent) { return "absent: $($Block.absent)" }
  $rx = $Block.rx_mb_s; $tx = $Block.tx_mb_s
  return [string]::Format([Globalization.CultureInfo]::InvariantCulture,
    'to the card {0:N0} MB/s ({1:N0}-{2:N0}), from it {3:N0} ({4:N0}-{5:N0}), n {6}',
    $rx.median, $rx.p10, $rx.p90, $tx.median, $tx.p10, $tx.p90, $Block.count)
}

# One line for a table or a console: "412 W (398-431), 97 %, n 37" or "absent: <reason>".
function Format-BoardPower($Block) {
  if ($null -eq $Block) { return 'not sampled' }
  if ($Block.absent) { return "absent: $($Block.absent)" }
  $w = $Block.watts
  $u = if ($null -ne $Block.util_pct) { ', {0:N0} %' -f $Block.util_pct.median } else { '' }
  return '{0:N0} W ({1:N0}-{2:N0}){3}, n {4}' -f $w.median, $w.p10, $w.p90, $u, $Block.count
}

Export-ModuleMember -Function Start-BoardPowerSampler, Stop-BoardPowerSampler, Read-BoardPowerSamples,
  Get-BoardPowerWindow, Get-BoardPower, Format-BoardPower, Start-BoardLinkSampler, Invoke-BoardLinkRounds,
  Read-BoardLinkSamples, Get-BoardLinkWindow, Get-BoardLink, Format-BoardLink
