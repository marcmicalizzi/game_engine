# Starts a tools test's child pwsh and says what became of it (roadmap T297;
# docs/ci/tool-output.md, "A child that never ran is not a wrong answer"). Tested by
# tools/test-child.Tests.ps1.
#
# A test that runs `& pwsh -File <script>` and reads the exit code cannot tell a script that gave the
# wrong answer from a pwsh that died before it read the script: both are a number that is not the one
# expected. Here a call ends in one of three verdicts:
#
#   answered    the script was reached and the process exited. Its code is the script's, unless a
#               signal or a crash ended it part-way, which the code then says (137; on Windows -1073741819, printed with its 0xC0000005).
#   never-ran   the host could not be started, or it exited before the script's first statement.
#   killed      it outlived -TimeoutSeconds and was stopped with everything it had started.
#
# An answered child can still be a fault: LeftRunning says that a process it started held its output
# open until the time was up, so something of the test's is running that no check would hear of.
#
# What tells the first two apart is a mark: the child runs tools/lib/TestChildStart.ps1, which writes
# a file and then becomes the script. An exit code cannot do it (a runtime that finds no memory to
# start in exits 137, which is a kill's code as well, and pwsh given no such script exits 64, which a
# script may use too: both seen under pwsh 7.4 on Linux), and neither can an empty output, which many
# scripts that ran leave.
#
# Nothing here tries a child again. One that never ran makes the next check fail, whatever that check
# asked (Confirm-TestChild): `exit code is not 0` is true of a child that never ran.
#
# In a test:
#     Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
#     in Test-That, after the condition:  $ok = Confirm-TestChild $ok
#     and where it prints FAIL:           Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
#     $r = Invoke-TestScript $tool list -Slot 1       # and $LASTEXITCODE, as after `& pwsh`

Set-StrictMode -Version Latest

$script:Shim = Join-Path $PSScriptRoot 'TestChildStart.ps1'
# Under CTest's 1500 s for a test, so a child that hangs is named by the test and not by CTest's kill.
$script:DefaultTimeoutSeconds = 900
$script:Last = $null                                                          # the last call that ended
$script:Unread = [System.Collections.Generic.List[object]]::new()             # faults no check has met
$script:Reported = @()                                                        # the faults the last check met
$script:Running = [System.Collections.Generic.List[object]]::new()            # Start-TestChild's, not yet seen to end

function Get-MachineState {
  <#
  .SYNOPSIS
    One line on what the machine looked like: load, free memory, processes, the temp folder's room,
    and on Linux the container's own limits. Never throws: what cannot be read is left out.
  #>
  $c = [cultureinfo]::InvariantCulture
  $said = @()
  $cpus = [Environment]::ProcessorCount
  if ($IsWindows) {
    try {
      $os = Get-CimInstance Win32_OperatingSystem -OperationTimeoutSec 20 -ErrorAction Stop
      $said += [string]::Format($c, 'memory {0:F0} of {1:F0} MB free, commit {2:F0} of {3:F0} MB free',
        $os.FreePhysicalMemory / 1024, $os.TotalVisibleMemorySize / 1024, $os.FreeVirtualMemory / 1024, $os.TotalVirtualMemorySize / 1024)
    } catch { $said += 'memory not read' }
    try {
      $load = (Get-CimInstance Win32_Processor -OperationTimeoutSec 20 -ErrorAction Stop | Measure-Object LoadPercentage -Average).Average
      $said = @([string]::Format($c, 'CPU {0:F0}% busy on {1} processors', $load, $cpus)) + $said
    } catch { $said = @("$cpus processors, load not read") + $said }
  } else {
    try { $said += "load average $((([System.IO.File]::ReadAllText('/proc/loadavg')) -split ' ')[0..2] -join ' ') on $cpus processors" } catch { $said += "$cpus processors, load not read" }
    try {
      $mem = @{}
      foreach ($line in [System.IO.File]::ReadAllLines('/proc/meminfo')) { if ($line -match '^(\w+):\s+(\d+) kB') { $mem[$Matches[1]] = [long]$Matches[2] / 1024 } }
      $said += [string]::Format($c, 'memory {0:F0} of {1:F0} MB available, swap {2:F0} of {3:F0} MB free', $mem['MemAvailable'], $mem['MemTotal'], $mem['SwapFree'], $mem['SwapTotal'])
    } catch { $said += 'memory not read' }
    # The container's limits, which /proc does not show (cgroup v2; absent outside one).
    foreach ($limit in @(@('memory', 'container memory'), @('pids', 'container tasks'))) {
      try {
        $now = [System.IO.File]::ReadAllText("/sys/fs/cgroup/$($limit[0]).current").Trim()
        $most = [System.IO.File]::ReadAllText("/sys/fs/cgroup/$($limit[0]).max").Trim()
        $said += "$($limit[1]) $now of $most"
      } catch { }
    }
  }
  try { $said += "$([System.Diagnostics.Process]::GetProcesses().Count) processes" } catch { }
  try { $said += [string]::Format($c, 'temp folder {0:F0} MB free', [System.IO.DriveInfo]::new([System.IO.Path]::GetTempPath()).AvailableFreeSpace / 1MB) } catch { }
  return ($said -join '; ')
}

# Text for a log line: no control character reaches it, colour sequences are dropped, and a long text
# keeps its head and its end, which is where a program says why it stopped.
function ConvertTo-LogText([AllowNull()][AllowEmptyString()][string]$Text, [int]$Most = 1200) {
  $t = ("$Text" -replace '\x1b\[[0-9;?]*[A-Za-z]', '').Replace("`r`n", "`n").Trim()
  if ($t.Length -gt $Most) { $half = [int]($Most / 2); $t = $t.Substring(0, $half) + "`n... $($t.Length - 2 * $half) characters left out ...`n" + $t.Substring($t.Length - $half) }
  return [regex]::Replace($t, '[\x00-\x08\x0b-\x1f\x7f]', { param($m) '\x{0:x2}' -f [int]$m.Value[0] })
}

# Whether the child wrote its mark whole: a full disk leaves the file with nothing in it.
function Test-Mark([string]$Path) {
  $f = [System.IO.FileInfo]::new($Path)
  return ($f.Exists -and $f.Length -gt 0)
}

# Why a child with no mark never ran, by what it said.
function Get-NeverRanWhy([string]$Said) {
  if ($Said -match '(?m)^test child: the mark could not be written') { return "the mark could not be written, so the script was not started" }
  return "the host exited before the script's first statement"
}

# The words of a call as it was asked for: not the shim's line, which is the same for all.
function Format-Call([string]$HostName, [string[]]$HostArguments, [string[]]$What, [string[]]$Arguments) {
  $words = @($HostName) + @($HostArguments) + @($What) + @($Arguments)
  $t = (@($words | Where-Object { $null -ne $_ } | ForEach-Object { if ($_ -eq '' -or $_ -match '\s') { "'$_'" } else { $_ } }) -join ' ')
  return (ConvertTo-LogText ($t -replace '\s*[\r\n]+\s*', ' ') 600) -replace "`n", ' '
}

# The lines a verdict is told in.
function Format-Child($Call) {
  $c = [cultureinfo]::InvariantCulture
  $code = if ($null -eq $Call.Code) { 'no exit code' } elseif ($Call.Code -lt 0) { "exit $($Call.Code), 0x$($Call.Code.ToString('X8', $c))" } else { "exit $($Call.Code)" }
  $took = [string]::Format($c, '{0:F1} s', $Call.Seconds)
  $head = switch ($Call.Verdict) {
    'never-ran' { "the child never ran ($code after $took): $($Call.Call)" }
    'killed' { "the child was killed by its test after ${took}: $($Call.Call)" }
    { $Call.LeftRunning } { "the child left a process running ($code after $took): $($Call.Call)"; break }
    default { "last child: answered, $code after ${took}: $($Call.Call)" }
  }
  $lines = @($head)
  if ($Call.Why) { $lines += "  why: $($Call.Why)" }
  $said = ConvertTo-LogText $Call.Out
  $lines += if ($said) { @($said -split "`n" | ForEach-Object { "  it said: $_" }) } else { '  it said nothing' }
  if ($Call.Verdict -ne 'answered' -or $Call.LeftRunning) {
    $lines += "  started $($Call.Started.ToString('yyyy-MM-dd HH:mm:ss.fff', $c)); not tried again"
    $lines += "  the machine then: $($Call.Machine)"
  }
  return $lines
}

# Keeps an ended call for the next check, and says a fault at once in one line: the test may stop on
# an error of its own (a report the child never wrote) before any check is made.
function Add-EndedCall($Call, [switch]$Quiet) {
  $script:Last = $Call
  if ($Call.Verdict -eq 'answered' -and -not $Call.LeftRunning) { return }
  $Call.Machine = Get-MachineState
  if ($Quiet) { return }
  $script:Unread.Add($Call)
  $lines = @(Format-Child $Call)
  Write-Host "  $($lines[0].TrimEnd()); $(@($lines | Select-Object -Skip 1 | ForEach-Object { $_.Trim() }) -join '; ')" -ForegroundColor Red
}

function New-Call([string]$Call) {
  return [pscustomobject]@{
    Verdict = 'never-ran'; Code = $null; Out = ''; Lines = @(); AllLines = @(); Err = ''; Why = ''
    Started = [datetime]::Now; Seconds = 0.0; Call = $Call; Machine = ''; Id = 0; LeftRunning = $false
  }
}

# One argument as text. Binding a string parameter is what gives a number its own spelling: `3d` typed
# as a bare word is the decimal 3, which a conversion or "$a" writes `3` and `& pwsh 3d` passes as `3d`.
function Get-Word([string]$Word) { return $Word }

# The words of an argument list as the program is handed them: what `& pwsh <words>` passes, so null is
# dropped, an array is its items and a number is as it was typed.
function ConvertTo-Words([AllowNull()][object[]]$Arguments) {
  foreach ($a in @($Arguments)) {
    if ($null -eq $a) { continue }
    if ($a -is [System.Collections.IEnumerable] -and $a -isnot [string]) { ConvertTo-Words @($a); continue }
    $word = Get-Word $a
    # -File binds `-Switch:$false` in a way a second binding does not keep; no test needs it.
    if ($word -match '^-[A-Za-z]\w*:($|\$?(true|false)$)') { throw "TestChild: write '$word' without its colon; a value bound by one does not reach the script" }
    $word
  }
}

function Invoke-TestChild {
  <#
  .SYNOPSIS
    Runs a script (or a -Command text) in a pwsh of its own and returns what became of it.
  .DESCRIPTION
    Returns Verdict (answered, never-ran, killed), Code (null when there was no process to give one),
    Out (both streams, a line at a time as they were read: `*>&1 | Out-String`) and AllLines (its
    lines), Lines (standard output's lines) and Err (standard error's text), Started, Seconds, Why, Machine, Id and
    LeftRunning. The child
    gets this process's environment, its current location and its standard input. $LASTEXITCODE is
    the child's code afterwards, as after `& pwsh`.

    A script that is not there is never-ran: the host started, and no statement of the script asked
    for was reached. Why and Out say which it was.
  .PARAMETER HostPath
    The program: `pwsh` as PATH finds it unless a test names its own.
  .PARAMETER Quiet
    For the tests of this module: says nothing and fails no check.
  #>
  [CmdletBinding(DefaultParameterSetName = 'Script')]
  param(
    [Parameter(Mandatory, ParameterSetName = 'Script', Position = 0)][string]$Script,
    [Parameter(ParameterSetName = 'Script')][AllowNull()][AllowEmptyCollection()][object[]]$Arguments = @(),
    [Parameter(Mandatory, ParameterSetName = 'Command')][string]$Command,
    [string]$HostPath = 'pwsh',
    [string[]]$HostArguments = @(),
    [int]$TimeoutSeconds = $script:DefaultTimeoutSeconds,
    [switch]$Quiet
  )
  $words = @(ConvertTo-Words $Arguments)
  $isScript = $PSCmdlet.ParameterSetName -eq 'Script'
  $call = New-Call (Format-Call $HostPath (@('-NoProfile') + $HostArguments) $(if ($isScript) { @("-File", $Script) } else { @("-Command", $Command) }) $words)
  $global:LASTEXITCODE = $null
  $mark = Join-Path ([System.IO.Path]::GetTempPath()) "engine-test-child-$([guid]::NewGuid().ToString('N')).mark"
  $where = (Get-Location -PSProvider FileSystem).ProviderPath
  $process = $null
  $clock = [System.Diagnostics.Stopwatch]::StartNew()
  try {
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $found = Get-Command -Name $HostPath -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    $psi.FileName = if ($found) { $found.Source } else { $HostPath }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.WorkingDirectory = $where
    $psi.Environment['ENGINE_TEST_CHILD_MARK'] = $mark
    foreach ($w in @('-NoProfile') + $HostArguments) { $psi.ArgumentList.Add($w) }
    if ($isScript) {
      $psi.Environment['ENGINE_TEST_CHILD_SCRIPT'] = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Script)
      $psi.ArgumentList.Add('-File'); $psi.ArgumentList.Add($script:Shim)
      foreach ($w in $words) { $psi.ArgumentList.Add($w) }
    } else {
      $psi.ArgumentList.Add('-Command')
      # As TestChildStart.ps1 does for a script.
      $psi.ArgumentList.Add('try { [IO.File]::WriteAllText($env:ENGINE_TEST_CHILD_MARK, "$PID") } catch { [Console]::Error.WriteLine("test child: the mark could not be written, so the script was not started: $($_.Exception.GetBaseException().Message)"); exit 73 }; $env:ENGINE_TEST_CHILD_MARK = $null; ' + $Command)
    }
    try { $process = [System.Diagnostics.Process]::Start($psi) } catch {
      $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }
      $number = if ($e -is [System.ComponentModel.Win32Exception]) { " (system error $($e.NativeErrorCode))" } else { '' }
      $call.Why = "the host could not be started: $($e.Message)$number"
    }
    if ($process) {
      $call.Id = $process.Id
      $all = [System.Text.StringBuilder]::new(); $out = [System.Collections.Generic.List[string]]::new(); $err = [System.Text.StringBuilder]::new()
      # Both pipes are read on this thread, each always holding one read, so neither fills while the
      # other is waited on.
      $streams = [System.Collections.Generic.List[object]]::new()
      foreach ($s in @(@($process.StandardOutput, $false), @($process.StandardError, $true))) {
        $streams.Add([pscustomobject]@{ Reader = $s[0]; IsErr = $s[1]; Next = $s[0].ReadLineAsync() })
      }
      $most = [long]$TimeoutSeconds * 1000
      while ($streams.Count -gt 0) {
        $left = $most - $clock.ElapsedMilliseconds
        if ($left -le 0) { break }
        $tasks = [System.Threading.Tasks.Task[]]@($streams | ForEach-Object { $_.Next })
        # In slices, so a test that is interrupted stops here.
        $i = [System.Threading.Tasks.Task]::WaitAny($tasks, [int][Math]::Min($left, 500))
        if ($i -lt 0) { continue }
        $s = $streams[$i]
        $line = $s.Next.Result
        if ($null -eq $line) { $streams.RemoveAt($i); continue }
        [void]$all.Append($line).Append([Environment]::NewLine)
        if ($s.IsErr) { [void]$err.Append($line).Append([Environment]::NewLine) } else { $out.Add($line) }
        $s.Next = $s.Reader.ReadLineAsync()
      }
      $ended = $process.WaitForExit([int][Math]::Max(0, [Math]::Min([int]::MaxValue, $most - $clock.ElapsedMilliseconds)))
      $marked = Test-Mark $mark
      if ($ended) {
        $call.Code = $process.ExitCode
        $call.Verdict = if ($marked) { 'answered' } else { 'never-ran' }
        if (-not $marked) { $call.Why = Get-NeverRanWhy $err.ToString() }
        elseif ($streams.Count -gt 0) { $call.LeftRunning = $true; $call.Why = "it exited, and a process it started still held its output open after the $TimeoutSeconds s this test gives a child; that process was not stopped" }
      } else {
        $call.Verdict = 'killed'
        $call.Why = "it was still running after the $TimeoutSeconds s this test gives a child, $(if ($marked) { "and had reached the script" } else { "and had not reached the script's first statement" })"
        try { $process.Kill($true) } catch { $call.Why += "; stopping it failed: $($_.Exception.Message)" }
        if ($process.WaitForExit(30000)) { $call.Code = $process.ExitCode } else { $call.Why += '; it did not end within 30 s of that' }
      }
      $call.Out = $all.ToString(); $call.Lines = $out.ToArray(); $call.Err = $err.ToString()
      $call.AllLines = if ($all.Length) { @(($call.Out -split '\r?\n') | Select-Object -SkipLast 1) } else { @() }
    }
  } finally {
    # Reached with the child alive only when this test is being stopped.
    if ($process -and -not $process.HasExited) { try { $process.Kill($true) } catch { } }
    if ($process) { $process.Dispose() }
    Remove-Item -LiteralPath $mark -Force -ErrorAction SilentlyContinue
  }
  $call.Seconds = $clock.Elapsed.TotalSeconds
  Add-EndedCall $call -Quiet:$Quiet
  $global:LASTEXITCODE = $call.Code
  return $call
}

function Invoke-TestScript {
  <#
  .SYNOPSIS
    `& pwsh -NoProfile -File <script> <arguments>` through Invoke-TestChild, its arguments typed as
    they are after `& pwsh`: Invoke-TestScript <script> [<argument> ...].
  #>
  if ($args.Count -lt 1) { throw 'TestChild: Invoke-TestScript <script> [<argument> ...]' }
  $rest = if ($args.Count -gt 1) { $args[1..($args.Count - 1)] } else { @() }
  return (Invoke-TestChild -Script $args[0] -Arguments $rest)
}

function Start-TestChild {
  <#
  .SYNOPSIS
    Starts a script in a pwsh that runs beside the test, its output in files, and returns its Process.
  .DESCRIPTION
    Standard output goes to -Log and standard error to <Log>.err; the mark is <Log>.<guid>.mark, so all of
    it is in the test's own scratch, which has to stand until the next check has read the verdict. A
    log used twice holds the later child's words. -ArgumentList is Start-Process's: words with a space carry their own
    quotes. The verdict is read when the process has ended: the next check after that fails if it never
    ran, and a failing check names the ones that have not reached their script yet.
  #>
  [CmdletBinding()]
  param(
    [Parameter(Mandatory)][string]$Script,
    [string[]]$ArgumentList = @(),
    [Parameter(Mandatory)][string]$Log,
    [string]$HostPath = 'pwsh',
    [string[]]$HostArguments = @()
  )
  $call = New-Call (Format-Call $HostPath (@('-NoProfile') + $HostArguments) @("-File", $Script) $ArgumentList)
  # A name of its own: a second child with the same -Log must not take the first one's mark away.
  $mark = "$Log.$([guid]::NewGuid().ToString('N')).mark"
  $saved = @($env:ENGINE_TEST_CHILD_MARK, $env:ENGINE_TEST_CHILD_SCRIPT)
  try {
    $env:ENGINE_TEST_CHILD_MARK = $mark; $env:ENGINE_TEST_CHILD_SCRIPT = $Script
    $process = Start-Process -FilePath $HostPath -PassThru -NoNewWindow -RedirectStandardOutput $Log -RedirectStandardError "$Log.err" `
      -ArgumentList (@('-NoProfile') + $HostArguments + @('-File', "`"$script:Shim`"") + $ArgumentList)
    $null = $process.Handle   # held, so the exit code can still be read once it has ended
  } catch {
    $call.Why = "the host could not be started: $($_.Exception.Message)"
    Add-EndedCall $call
    throw
  } finally { $env:ENGINE_TEST_CHILD_MARK = $saved[0]; $env:ENGINE_TEST_CHILD_SCRIPT = $saved[1] }
  $call.Id = $process.Id
  $script:Running.Add([pscustomobject]@{ Process = $process; Mark = $mark; Log = $Log; Call = $call })
  return $process
}

# Reads the verdict of every started child that has ended since the last look.
function Update-Started {
  foreach ($r in @($script:Running)) {
    if (-not $r.Process.HasExited) { continue }
    [void]$script:Running.Remove($r)
    $r.Call.Code = $r.Process.ExitCode
    try { $r.Call.Seconds = ($r.Process.ExitTime - $r.Call.Started).TotalSeconds } catch { }
    if (Test-Mark $r.Mark) { $r.Call.Verdict = 'answered'; continue }
    # Start-Process copies the output into the files from this process on Linux, and its last lines may
    # come after the exit: 258 of 1600 looks at a load of 8 found the file still empty, none after this.
    try { $null = $r.Process.WaitForExitAsync().Wait(5000) } catch { }
    $r.Call.Out = @($r.Log, "$($r.Log).err" | ForEach-Object { try { [System.IO.File]::ReadAllText($_) } catch { } }) -join "`n"
    $r.Call.Why = Get-NeverRanWhy $r.Call.Out
    Add-EndedCall $r.Call
  }
}

function Confirm-TestChild {
  <#
  .SYNOPSIS
    A check's result, made false when a child since the last check never ran, was killed or left a
    process running.
  .DESCRIPTION
    Once a fault: the checks after it are judged by what they ask, and the test has failed already.
  #>
  param([bool]$Ok)
  Update-Started
  $script:Reported = @($script:Unread)
  $script:Unread.Clear()
  return ($Ok -and $script:Reported.Count -eq 0)
}

function Get-TestChildReport {
  <#
  .SYNOPSIS
    The lines a failed check prints: the children that gave no answer, or the last one that did, and
    any started child that has not reached its script.
  #>
  if ($script:Reported.Count -gt 0) { foreach ($c in $script:Reported) { Format-Child $c } }
  elseif ($script:Last) { Format-Child $script:Last }
  foreach ($r in @($script:Running)) {
    if (-not (Test-Mark $r.Mark)) { "a child is started and has not reached its script's first statement (process $($r.Call.Id)): $($r.Call.Call)" }
  }
}

Export-ModuleMember -Function Invoke-TestChild, Invoke-TestScript, Start-TestChild, Confirm-TestChild, Get-TestChildReport, Get-MachineState
