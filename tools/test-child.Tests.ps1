#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/lib/TestChild.psm1, which every tools test starts its child pwsh through. Runs
  under CTest as `tools.test_child`.

.DESCRIPTION
  The three verdicts (roadmap T297; docs/ci/tool-output.md, "A child that never ran is not a wrong
  answer"): a child that answers 0 or 2, one whose host cannot be started, one whose host dies before
  the script, one whose script is not there, and one that outlives its timeout and leaves no process;
  that the script sees what `pwsh -File` gives it (its arguments, its directory, its exit code when it
  runs off its end or throws); a child started beside the test; that a fault fails the next check
  whatever it asked, once, with the machine's state in the message; and that no tools test starts a
  child pwsh another way without saying why.

      pwsh tools/test-child.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$scratch = Join-Path ([IO.Path]::GetTempPath()) "engine-test-child-tests-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $scratch | Out-Null

# This file's own Test-That asks nothing of Confirm-TestChild, whose answers it checks.
function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$Seen = $null) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false; Write-Host "       ($($_.Exception.Message))" }
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    if ($Seen) { try { @(& $Seen) | ForEach-Object { Write-Host "       saw: $_" } } catch { Write-Host "       (what it saw does not print: $($_.Exception.Message))" } }
  }
}

function New-Script([string]$name, [string]$text) {
  $path = Join-Path $scratch $name
  [IO.File]::WriteAllText($path, $text)
  return $path
}

# Runs $what with the system's temp folder at $path: TMPDIR on Linux, TMP and TEMP on Windows.
function Use-Temp([string]$path, [scriptblock]$what) {
  $names = @('TMPDIR', 'TMP', 'TEMP')
  $saved = @($names | ForEach-Object { [Environment]::GetEnvironmentVariable($_) })
  try {
    foreach ($n in $names) { [Environment]::SetEnvironmentVariable($n, $path) }
    & $what
  } finally {
    # A null given to a .NET string parameter arrives as '', which from .NET 9 on sets an empty variable.
    for ($i = 0; $i -lt $names.Count; $i++) {
      if ($null -eq $saved[$i]) { Remove-Item -LiteralPath "Env:$($names[$i])" -ErrorAction SilentlyContinue }
      else { [Environment]::SetEnvironmentVariable($names[$i], $saved[$i]) }
    }
  }
}

# A pwsh that starts and dies before it reads a script: the program is there, and its runtime cannot
# begin. On Linux that is a shell giving the real pwsh too little address space, which is .NET's own
# failure to start; on Windows a batch file that says so and exits, which stands in for it.
function New-DyingHost([string]$name) {
  if ($IsWindows) { return New-Script "$name.cmd" "@echo Failed to create CoreCLR, HRESULT: 0x8007000E 1>&2`r`n@exit 137`r`n" }
  $path = New-Script $name "#!/bin/sh`nulimit -v 300000`nexec '$((Get-Process -Id $PID).Path)' `"`$@`"`n"
  & chmod +x $path
  return $path
}

try {
  Write-Host 'the verdicts'
  $zero = New-Script 'zero.ps1' "'one line'`nexit 0`n"
  $r = Invoke-TestChild -Script $zero -Quiet
  Test-That 'a child that answers 0: answered, its code and its line' {
    $r.Verdict -eq 'answered' -and $r.Code -eq 0 -and $r.Out -eq "one line$([Environment]::NewLine)" -and ($r.Lines -join '|') -eq 'one line' -and $r.Err -eq '' -and
      $LASTEXITCODE -eq 0 -and $r.Seconds -gt 0 -and $r.Id -gt 0 -and ([datetime]::Now - $r.Started).TotalSeconds -ge $r.Seconds
  } { $r | Out-String }
  $two = New-Script 'two.ps1' "'to stdout'`n[Console]::Error.WriteLine('to stderr')`nexit 2`n"
  $r = Invoke-TestChild -Script $two -Quiet
  Test-That 'one that answers 2: answered, both streams in Out and each by itself, and $LASTEXITCODE is 2' {
    $r.Verdict -eq 'answered' -and $r.Code -eq 2 -and $LASTEXITCODE -eq 2 -and $r.Out -match '(?m)^to stdout\r?$' -and $r.Out -match '(?m)^to stderr\r?$' -and
      $r.AllLines.Count -eq 2 -and ($r.Lines -join '|') -eq 'to stdout' -and $r.Err.Trim() -eq 'to stderr'
  } { $r | Out-String }
  $r = Invoke-TestChild -Command "'said'; exit 5" -Quiet
  Test-That 'a -Command text is told apart the same way' { $r.Verdict -eq 'answered' -and $r.Code -eq 5 -and ($r.Lines -join '|') -eq 'said' } { $r | Out-String }

  $r = Invoke-TestChild -Command "'said' )" -Quiet
  Test-That 'a -Command text that does not parse is never-ran: no statement of it ran, the mark''s included' {
    $r.Verdict -eq 'never-ran' -and $r.Code -eq 1 -and $r.Lines.Count -eq 0 -and $r.Err -match 'Unexpected token'
  } { $r | Out-String }

  $r = Invoke-TestChild -Script $zero -HostPath (Join-Path $scratch 'no-such-host') -Quiet
  Test-That 'a host that is not there: never-ran, no code, and the system''s own reason' {
    $r.Verdict -eq 'never-ran' -and $null -eq $r.Code -and $null -eq $LASTEXITCODE -and $r.Why -match '^the host could not be started: .+\(system error \d+\)$' -and $r.Machine
  } { $r | Out-String }
  $dying = New-DyingHost 'dying-host'
  $r = Invoke-TestChild -Script $two -HostPath $dying -Quiet
  Test-That 'a host that dies before the script: never-ran, with its code and what it said' {
    $r.Verdict -eq 'never-ran' -and $r.Code -ne 0 -and $r.Why -match 'before the script''s first statement' -and $r.Out -match 'Failed to create CoreCLR' -and $r.Out -notmatch 'to stdout'
  } { $r | Out-String }
  # Not answered, though a pwsh ran: no statement of the script the test named was reached, and a
  # test that spells its script wrongly must not pass on "the exit code is not 0".
  $r = Invoke-TestChild -Script (Join-Path $scratch 'no-such-script.ps1') -Quiet
  Test-That 'a script that is not there: never-ran, and it says there is no script' {
    $r.Verdict -eq 'never-ran' -and $r.Code -eq 64 -and $r.Out -match 'there is no script at ' -and $r.Out -match 'no-such-script'
  } { $r | Out-String }

  # The mark goes to the temp folder, so a temp folder that is not there refuses it, as a full one does.
  # This one is under a file, so nothing can make it: pwsh on Windows is expected to make a missing
  # temp folder as it starts.
  $gone = Use-Temp (Join-Path $zero 'temp') { Invoke-TestChild -Script $two -Quiet; Invoke-TestChild -Command "'said'; exit 5" -Quiet }
  Test-That 'a mark that cannot be written, for a script and for a -Command: never-ran, saying so, and nothing of either was run' {
    $gone.Count -eq 2 -and @($gone | Where-Object { $_.Verdict -eq 'never-ran' -and $_.Code -eq 73 -and $_.Lines.Count -eq 0 -and
          $_.Err -match '(?m)^test child: the mark could not be written, so the script was not started: ' -and $_.Why -match '^the mark could not be written' }).Count -eq 2
  } { $gone | Out-String }

  # The sleeper starts a sleeper of its own and both write their ids, so what is left behind is looked
  # for by id. The timeout is what ends the case, so it is long enough for two starts beside a full
  # machine: 20 s. With no id written there was nothing to look for, and the check fails.
  $ids = Join-Path $scratch 'sleepers.txt'
  $sleeper = New-Script 'sleeper.ps1' @"
param([string]`$Depth = 'first')
[IO.File]::AppendAllText('$ids', "`$PID ")
if (`$Depth -eq 'first') { & '$((Get-Process -Id $PID).Path)' -NoProfile -File `$PSCommandPath second } else { Start-Sleep 600 }
"@
  # A killed .NET process leaves its diagnostic pipes in the temp folder: here in this test's own.
  # The marks are listed there too: in the shared folder another test's come and go.
  $r, $markFolder = Use-Temp $scratch { Invoke-TestChild -Script $sleeper -TimeoutSeconds 20 -Quiet; [IO.Path]::GetTempPath() }
  $marks = @(Get-ChildItem -LiteralPath $markFolder -Filter 'engine-test-child-*.mark' -File)
  # The kill is sent to both and only the child is waited for, so the other may be seen ending.
  $wrote = { if (Test-Path -LiteralPath $ids) { [IO.File]::ReadAllText($ids).Trim() } else { '' } }
  $asleep = { @((& $wrote) -split ' ' | Where-Object { $_ } | Where-Object { $sleeping = Get-Process -Id $_ -ErrorAction SilentlyContinue; $sleeping -and $sleeping.ProcessName -like 'pwsh*' }) }
  $until = [DateTime]::UtcNow.AddSeconds(60)
  while (@(& $asleep).Count -gt 0 -and [DateTime]::UtcNow -lt $until) { Start-Sleep -Milliseconds 50 }
  $left = @(& $asleep)
  # On Linux an id is listed until its parent reaps it, so what is left is told by its state and its
  # parent: a zombie under process 1 was killed and nothing reaped it, any other was missed by the kill.
  $states = @(if ($IsLinux) {
      foreach ($id in $left) {
        try { "${id}: $((@([IO.File]::ReadAllLines("/proc/$id/status") -match '^(State|PPid):') -replace '\s+', ' ') -join ', ')" } catch { "${id}: gone since" }
      }
    })
  Test-That 'one that outlives its timeout: killed, saying it had reached the script, and no process of its left' {
    $r.Verdict -eq 'killed' -and $r.Seconds -ge 20 -and $r.Why -match 'after the 20 s this test gives a child, and had reached the script' -and (& $wrote) -match '^\d+' -and $left.Count -eq 0
  } { $r | Out-String; "ids: $(& $wrote); left: $($left -join ' ')"; $states }
  Test-That 'and its mark is gone from the temp folder, which is this test''s own while it looks' {
    $marks.Count -eq 0 -and $markFolder.TrimEnd('\', '/') -eq $scratch
  } { $markFolder; $marks }

  # The child ends at once and what it started keeps its output: nothing but the wait would show it.
  $lingers = New-Script 'lingers.ps1' @"
`$i = [System.Diagnostics.ProcessStartInfo]::new('$((Get-Process -Id $PID).Path)', '-NoProfile -Command Start-Sleep 600')
`$i.UseShellExecute = `$false
"left `$([System.Diagnostics.Process]::Start(`$i).Id)"
exit 0
"@
  Write-Host '  (the next line is the case''s own: a child that leaves a process running)'
  $r = Invoke-TestChild -Script $lingers -TimeoutSeconds 30
  $heard = -not (Confirm-TestChild $true)
  $told = @(Get-TestChildReport) -join "`n"
  $null = Confirm-TestChild $true   # met: the report is about the children after it again
  if ($r.Out -match 'left (\d+)') {
    Get-Process -Id ([int]$Matches[1]) -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -like 'pwsh*' } | Stop-Process -Force -ErrorAction SilentlyContinue
  }
  Test-That 'one that answered and left a process holding its output: its code, and a fault at the next check that says so' {
    $r.Verdict -eq 'answered' -and $r.Code -eq 0 -and $r.LeftRunning -and $heard -and $told -match '^the child left a process running \(exit 0 after ' -and $told -match 'that process was not stopped'
  } { $r | Out-String; $told }

  $before = $env:TMP
  try {
    Remove-Item -LiteralPath Env:TMP -ErrorAction SilentlyContinue
    $within = Use-Temp $scratch { $env:TMP }
    Test-That 'the three variables are put back, one that was not set by its absence' { $within -eq $scratch -and -not (Test-Path -LiteralPath Env:TMP) }
  } finally { if ($null -ne $before) { $env:TMP = $before } }

  Write-Host 'the script sees what `pwsh -File` gives it'
  $echo = New-Script 'echo.ps1' @'
param([string]$Name, [int]$Slot, [switch]$Force, [Parameter(ValueFromRemainingArguments)]$Rest)
"name=[$Name] slot=$Slot force=$Force rest=[$($Rest -join '|')] in=$PSScriptRoot marks=$env:ENGINE_TEST_CHILD_MARK$env:ENGINE_TEST_CHILD_SCRIPT here=$PWD"
'@
  $words = @('-Force', 'loose', '--long', "a`nb", 'q"u''o\te\')
  Push-Location -LiteralPath $scratch
  try { $r = Invoke-TestScript $echo -Name 'two words' -Slot 3 @words } finally { Pop-Location }
  Test-That 'named, switch and loose arguments, spaces, quotes and a newline; its own directory and the test''s location; no variable of the helper''s' {
    $r.Code -eq 0 -and $r.Out.Replace("`r`n", "`n") -eq "name=[two words] slot=3 force=True rest=[loose|--long|a`nb|q`"u'o\te\] in=$scratch marks= here=$scratch`n"
  } { $r | Out-String }
  $any = New-Script 'any.ps1' "`$args -join '|'`n"
  $r = Invoke-TestScript $any -A '' $null 3d 0x10 1.50 one, two
  Test-That 'an empty word is passed, null is not, a bare word that reads as a number arrives as it was typed (3d) and an array is its items' { ($r.Lines -join '') -eq '-A||3d|0x10|1.50|one|two' } { $r | Out-String }
  $threw = ''
  try { Invoke-TestScript $echo -Force:$false } catch { $threw = $_.Exception.Message }
  Test-That 'a value bound with a colon, which would not arrive, is refused' { $threw -match 'without its colon' }
  # The program a script ran last returned 7 and the script goes on to its end: 0, as under -File.
  $off = New-Script 'off.ps1' "& '$((Get-Process -Id $PID).Path)' -NoProfile -Command 'exit 7'`n'went on'`n"
  $throws = New-Script 'throws.ps1' "throw 'the reason'`n"
  $r = Invoke-TestChild -Script $off -Quiet
  $t = Invoke-TestChild -Script $throws -Quiet
  Test-That 'a script that runs off its end exits 0 whatever its last program returned, and one that throws exits 1 with its error' {
    $r.Verdict -eq 'answered' -and $r.Code -eq 0 -and $r.Out -match 'went on' -and $t.Verdict -eq 'answered' -and $t.Code -eq 1 -and $t.Err -match 'the reason' -and $t.Out -match 'throws\.ps1'
  } { $r | Out-String; $t | Out-String }
  $odd = New-Script 'odd.ps1' "[Console]::Out.WriteLine([char]27 + '[31mred' + [char]27 + '[0m caf' + [char]7 + ' <&> 50% ``tick``')`nexit 3`n"
  $null = Invoke-TestChild -Script $odd -Quiet
  $told = @(Get-TestChildReport)
  Test-That 'the report prints a child''s text as it is, with no control character and no colour sequence in it' {
    ($told -join "`n") -match 'answered, exit 3 after' -and $told -contains '  it said: red caf\x07 <&> 50% `tick`' -and -not (($told -join "`n") -match '[\x00-\x09\x0b-\x1f]')
  } { $told }

  # No child on Linux exits below 0, so the line is asked for with a call made up here.
  $crashed = [pscustomobject]@{ Verdict = 'answered'; Code = -1073741819; Out = ''; Why = ''; Seconds = 1.0; Call = 'x'; LeftRunning = $false }
  $told = @(& (Get-Module TestChild) { param($c) Format-Child $c } $crashed)
  Test-That 'a code below 0 is printed with its hexadecimal, which is how a Windows crash is looked up' { $told[0] -eq 'last child: answered, exit -1073741819, 0xC0000005 after 1.0 s: x' } { $told }

  Write-Host 'a fault fails the next check'
  # Test-That as a tools test has it, in a pwsh of its own, over a host that cannot start. Every check
  # here holds of a child that never ran.
  $module = Join-Path $PSScriptRoot 'lib/TestChild.psm1'
  $user = New-Script 'user.ps1' @"
`$ErrorActionPreference = 'Stop'
Import-Module '$module' -Force
function Test-That([string]`$what, [scriptblock]`$condition) {
  `$ok = [bool](& `$condition)
  `$ok = Confirm-TestChild `$ok
  if (`$ok) { Write-Host "  ok   `$what" } else { Write-Host "  FAIL `$what"; Get-TestChildReport | ForEach-Object { Write-Host "       `$_" } }
}
`$r = Invoke-TestChild -Script '$two' -HostPath '$dying'
Test-That 'refused, so not 0' { `$r.Code -ne 0 }
Test-That 'and a second look' { `$r.Code -ne 0 }
`$r = Invoke-TestScript '$two'
Test-That 'answered 2' { `$r.Code -eq 2 }
Test-That 'a wrong answer' { `$r.Code -eq 1 }
"@
  $r = Invoke-TestChild -Script $user -Quiet
  $said = $r.Out.Replace("`r`n", "`n")
  Test-That 'a check that would hold of a child that never ran fails, once, and says so' {
    $said -match '(?m)^  FAIL refused, so not 0\n       the child never ran \(exit \d+ after \d+\.\d s\): .+two\.ps1$' -and $said -match '(?m)^  ok   and a second look$'
  } { $said }
  # Windows gives its load and memory within 20 s or the line says that it did not, as a full machine may.
  $stateRead = if ($IsWindows) { '(CPU \d+% busy on \d+ processors|\d+ processors, load not read); memory (\d+ of \d+ MB|not read)' }
               else { 'load average [\d.]+ [\d.]+ [\d.]+ on \d+ processors; memory \d+ of \d+ MB' }
  Test-That 'with why, what the host said, when, that it was not tried again, and the machine''s load and memory' {
    $said -match '(?m)^         why: the host exited before the script''s first statement$' -and $said -match '(?m)^         it said: Failed to create CoreCLR' -and
      $said -match '(?m)^         started \d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}; not tried again$' -and
      $said -match "(?m)^         the machine then: $stateRead"
  } { $said }
  Test-That 'it was said once at the start too, in one line, for a test that stops before its check' { @($said -split "`n" | Where-Object { $_ -match '^  the child never ran .+; why: .+; the machine then: ' }).Count -eq 1 } { $said }
  Test-That 'a wrong answer is still a wrong answer: the child answered, with its code and its words' {
    $said -match '(?m)^  ok   answered 2$' -and $said -match '(?m)^  FAIL a wrong answer\n       last child: answered, exit 2 after \d+\.\d s: .+two\.ps1\n' -and $said -match '(?m)^         it said: to stderr$'
  } { $said }

  Write-Host 'a child beside the test'
  $go = Join-Path $scratch 'go'
  $waits = New-Script 'waits.ps1' "param([string]`$Say)`n`$Say`nwhile (-not (Test-Path -LiteralPath '$go')) { Start-Sleep -Milliseconds 50 }`nexit 4`n"
  $p = Start-TestChild -Script $waits -ArgumentList '-Say', '"two words"' -Log (Join-Path $scratch 'waits.log')
  $running = Confirm-TestChild $true
  [IO.File]::WriteAllText($go, 'go')
  $ended = $p.WaitForExit(120000)
  $null = $p.WaitForExitAsync().Wait(5000)   # its output is copied by this process on Linux, and may end after it
  Test-That 'one still running is no fault, its output is in its log and its code its own' {
    $running -and $ended -and $p.ExitCode -eq 4 -and (Confirm-TestChild $true) -and [IO.File]::ReadAllText((Join-Path $scratch 'waits.log')).Trim() -eq 'two words'
  }
  Write-Host '  (the next line is the case''s own: a started child whose host dies)'
  $p = Start-TestChild -Script $waits -Log (Join-Path $scratch 'dies.log') -HostPath $dying
  $ended = $p.WaitForExit(120000)
  $after = Confirm-TestChild $true
  $told = @(Get-TestChildReport) -join "`n"
  # One log for both, and the second leaves no mark: the first one's must still be there to read.
  Write-Host '  (and so is the next)'
  $null = (Start-TestChild -Script $two -Log (Join-Path $scratch 'same.log')).WaitForExit(120000)
  $null = (Start-TestChild -Script $two -Log (Join-Path $scratch 'same.log') -HostPath $dying).WaitForExit(120000)
  $null = Confirm-TestChild $true
  $lost = @(Get-TestChildReport | Where-Object { $_ -match '^the child never ran ' })
  Test-That 'one that answered is not lost to a second child that used its log and died' { $lost.Count -eq 1 -and $lost[0] -match 'dying-host' } { $lost }
  Test-That 'one whose host died is a fault at the next check, with what its logs hold' { $ended -and -not $after -and $told -match '^the child never ran \(exit ' -and $told -match 'it said: Failed to create CoreCLR' } { $told }

  Write-Host 'the tools tests'
  # A test that starts a pwsh another way says why on that line or the one above.
  $self = '\(?(\[(System\.)?Environment\]::ProcessPath|\(Get-Process -Id \$PID\)\.Path)'
  $starts = "&\s*(pwsh\s|\`$pwsh\w*\s|$self)|Start-Process\s+(-FilePath\s+)?(pwsh\s|\`$pwsh\w*\s|\`$held\s|$self)|ProcessStartInfo\]::new\((\`$pwsh\w*|$self)"
  $bare = @()
  $looked = 0
  $open = @()
  foreach ($file in Get-ChildItem -LiteralPath $PSScriptRoot -Recurse -File -Filter '*.Tests.ps1') {
    if ($file.FullName -eq $PSCommandPath) { continue }
    $looked++
    $lines = @([IO.File]::ReadAllLines($file.FullName))
    # A fault is read by the next check, so a file's last one asks nothing but that.
    if (@($lines) -match 'TestChild\.psm1' -and @($lines -match '^\s*(Test-That|Check|Expect) ')[-1] -notmatch 'no child was lost after the last check above') { $open += $file.Name }
    for ($i = 0; $i -lt $lines.Count; $i++) {
      if ($lines[$i] -match '^\s*#' -or $lines[$i] -notmatch $starts) { continue }
      if ($lines[$i] -match '# test-child: direct, \S' -or ($i -gt 0 -and $lines[$i - 1] -match '^\s*# test-child: direct, \S')) { continue }
      $bare += "$($file.Name):$($i + 1): $($lines[$i].Trim())"
    }
  }
  Test-That 'every other one starts its child pwsh through this module, or says why not (`# test-child: direct, <reason>`)' { $looked -ge 25 -and $bare.Count -eq 0 } { "$looked files"; $bare }
  Test-That 'and each that does ends on a check a child lost after the others fails (`no child was lost after the last check above`)' { $open.Count -eq 0 } { $open }
} finally {
  if ($KeepTemp) { Write-Host "kept $scratch" } else { Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed:" -ForegroundColor Red
  foreach ($f in $failures) { Write-Host "  - $f" }
  exit 1
}
Write-Host "test-child: $checks checks passed" -ForegroundColor Green
exit 0
