#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for the card's watts beside a flight (tools/lib/BoardPower.psm1, roadmap T257). Runs under
  CTest as `tools.board_power`.

.DESCRIPTION
  No GPU and no nvidia-smi: canned sampler lines are reduced over measured windows (inside them only,
  the percentiles, `[N/A]`, a card nvidia-smi does not find, no window at all; the clocks beside the
  watts, T275: read, `[N/A]`, a line cut short, a file from before them), and a stand-in for
  nvidia-smi (ENGINE_BOARD_POWER_SMI, a script printing a line every 50 ms until it is stopped) is
  started and stopped: the samples land in the run's folder and the sampler is gone afterwards,
  also when the tool that started it ends without running its `finally`. The link's sampler (R227)
  runs over a stand-in that prints only when its count is reached, and is stopped in mid-round: it
  leaves by itself and its file holds whole rounds. Then tools/flythrough.ps1
  over a stand-in engine-view puts the watts of its measured window in summary.json and the table,
  and tools/frame-budget.ps1 -FromSummaries reports them as a column held to no limit.

      pwsh tools/board-power.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Import-Module (Join-Path $PSScriptRoot 'lib/BoardPower.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/FrameBudget.psm1') -Force

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  $ok = Confirm-TestChild $ok
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    Get-TestChildReport | ForEach-Object { Write-Host "       $_" }
  }
}

# A sampler line as nvidia-smi writes it (local time), `ms` after a fixed local instant.
$t0 = [datetime]::new(2026, 11, 30, 21, 0, 0, [DateTimeKind]::Local)
$t0ms = ([DateTimeOffset]$t0).ToUnixTimeMilliseconds()
function Line([int]$ms, [string]$w, [string]$u = '97', [string]$m = '12000') {
  '{0}, {1}, {2}, {3}' -f $t0.AddMilliseconds($ms).ToString('yyyy/MM/dd HH:mm:ss.fff', [Globalization.CultureInfo]::InvariantCulture), $w, $u, $m
}
function Window([int]$from, [int]$to, [int]$repeat = 0) {
  [pscustomobject]@{ repeat = $repeat; start_unix_ms = $t0ms + $from; end_unix_ms = $t0ms + $to }
}

Write-Host 'reading the lines'
$read = Read-BoardPowerSamples -Lines @((Line 0 '410.25'), (Line 250 '[N/A]' '[N/A]'), '', 'garbage')
Test-That 'a line is a sample on the wall clock, and [N/A] is no number' {
  $read.Samples.Count -eq 2 -and $read.Samples[0].UnixMs -eq $t0ms -and $read.Samples[0].watts -eq 410.25 -and
  $null -eq $read.Samples[1].watts -and $null -eq $read.Samples[1].util_pct -and $read.Samples[1].memory_mib -eq 12000
}
Test-That 'a line that is not a sample is kept for the reason' { $read.Said -eq 'garbage' }

Write-Host 'the measured frames only'
# The load at 100 W, two repeats' frames at 400..490 W, the warm-up between them at 999 W.
$lines = @((Line 0 '100'), (Line 250 '100'))
for ($i = 0; $i -lt 10; $i++) { $lines += Line (1000 + 250 * $i) ("{0}" -f (400 + 10 * $i)) }
$lines += Line 4000 '999'; $lines += Line 4250 '999'
for ($i = 0; $i -lt 10; $i++) { $lines += Line (5000 + 250 * $i) ("{0}" -f (400 + 10 * $i)) }
$lines += Line 9000 '50'
$samples = (Read-BoardPowerSamples -Lines $lines).Samples
$b = Get-BoardPowerWindow -Samples $samples -Windows @((Window 1000 3250 0), (Window 5000 7250 1))
# A window counts from its start plus a second (the trailing average) to its end plus 250 ms:
# 2000..3500 and 6000..7500, six samples each (440..490 W), the 999 W warm-up at 4000 outside.
Test-That 'only the samples of a window''s own frames count, both ends included' { $b.count -eq 12 -and -not $b.absent }
Test-That 'the median and the 10th and 90th percentiles are interpolated between ranks' {
  $b.watts.median -eq 465 -and $b.watts.p10 -eq 441 -and $b.watts.p90 -eq 489 -and $b.watts.count -eq 12
}
Test-That 'utilisation and memory are reduced the same way' { $b.util_pct.median -eq 97 -and $b.memory_mib.p90 -eq 12000 }
Test-That 'and the line says watts, range, utilisation and count' { (Format-BoardPower $b) -eq '465 W (441-489), 97 %, n 12' }
$lead = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((Line 10500 '999'), (Line 11000 '400'), (Line 11500 '400'), (Line 12000 '400'))).Samples -Windows @((Window 10000 12000))
Test-That 'a sample in the window''s first second (the warm-up''s average) is left out' { $lead.count -eq 3 -and $lead.watts.median -eq 400 -and $lead.watts.p90 -eq 400 }
$short = Get-BoardPowerWindow -Samples $samples -Windows @((Window 1000 1500))
Test-That 'a window shorter than the average: absent, saying so' { $short.absent -match 'shorter than the average' -and $null -eq $short.watts }
# The sampler's one offset (`<csv>.offset`): a stamp read in it, not in whatever the local zone says
# that hour is (the hour a clock falls back is ambiguous).
$localMin = [int]([DateTimeOffset]$t0).Offset.TotalMinutes
$off = Read-BoardPowerSamples -Lines @((Line 0 '400')) -OffsetMinutes ($localMin + 60)
Test-That 'a stamp is read in the sampler''s own offset' { $off.Samples[0].UnixMs -eq ($t0ms - 3600000) }

Write-Host 'the clocks beside the watts (T275)'
# A line with the sampler's two clock columns behind the four it had, in MHz: the SM's, the memory's.
function ClockLine([int]$ms, [string]$w, [string]$sm, [string]$mem) { '{0}, {1}, {2}' -f (Line $ms $w), $sm, $mem }
# The window 1000..3000 counts 2000..3250: five samples, the first on its edge, with an idle clock at
# 1000 (before the lead) and at 3500 (past the tail) outside it.
$clockRows = @(@(1000, '300', '210', '405'), @(2000, '400', '2600', '14001'), @(2250, '410', '2620', '14001'), @(2500, '420', '2640', '14001'),
               @(2750, '430', '2660', '14001'), @(3000, '440', '2680', '14001'), @(3500, '450', '210', '405'))
$clocked = Read-BoardPowerSamples -Lines @($clockRows | ForEach-Object { ClockLine $_[0] $_[1] $_[2] $_[3] })
$plain = Read-BoardPowerSamples -Lines @($clockRows | ForEach-Object { Line $_[0] $_[1] })
Test-That 'a line''s last two columns are the clocks, and the four before them read as they did' {
  $s = $clocked.Samples[1]
  $clocked.Samples.Count -eq 7 -and -not $clocked.Said -and $s.sm_clock_mhz -eq 2600 -and $s.memory_clock_mhz -eq 14001 -and
  $s.watts -eq 400 -and $s.util_pct -eq 97 -and $s.memory_mib -eq 12000
}
$cb = Get-BoardPowerWindow -Samples $clocked.Samples -Windows @((Window 1000 3000))
$pb = Get-BoardPowerWindow -Samples $plain.Samples -Windows @((Window 1000 3000))
Test-That 'the clocks are reduced over the samples the watts are, both edges the same' {
  $cb.count -eq 5 -and $cb.sm_clock_mhz.median -eq 2640 -and $cb.sm_clock_mhz.p10 -eq 2608 -and $cb.sm_clock_mhz.p90 -eq 2672 -and
  $cb.sm_clock_mhz.count -eq 5 -and $cb.memory_clock_mhz.median -eq 14001 -and $cb.memory_clock_mhz.count -eq 5 -and $cb.clocks_absent -eq ''
}
Test-That 'the block''s first six keys and their text are what they are without the clocks, and so is the line' {
  $old = @('count', 'watts', 'util_pct', 'memory_mib', 'absent', 'instrument')
  (@($cb.PSObject.Properties.Name) -join ',') -ceq (($old + @('sm_clock_mhz', 'memory_clock_mhz', 'clocks_absent')) -join ',') -and
  ($cb | Select-Object $old | ConvertTo-Json -Depth 4) -ceq ($pb | Select-Object $old | ConvertTo-Json -Depth 4) -and
  $pb.watts.median -eq 420 -and (Format-BoardPower $cb) -ceq (Format-BoardPower $pb)
}
Test-That 'a file kept from before the clocks: its watts as before, the clocks absent saying why, never a zero' {
  $pb.count -eq 5 -and $pb.absent -eq '' -and $null -eq $pb.sm_clock_mhz -and $null -eq $pb.memory_clock_mhz -and
  $pb.clocks_absent -match 'no clock columns' -and $null -eq $plain.Samples[0].sm_clock_mhz
}
# A comma culture made from the invariant one, since a container's pwsh may run with no named cultures.
$savedCulture = [cultureinfo]::CurrentCulture
$comma = [cultureinfo]::InvariantCulture.Clone(); $comma.NumberFormat.NumberDecimalSeparator = ','; $comma.NumberFormat.NumberGroupSeparator = '.'
try { [cultureinfo]::CurrentCulture = $comma; $cc = Read-BoardPowerSamples -Lines @((ClockLine 0 '410.25' '2655.5' '14001')) } finally { [cultureinfo]::CurrentCulture = $savedCulture }
Test-That 'a clock is read with a point for its decimal under a comma culture, as the watts are' {
  $cc.Samples[0].watts -eq 410.25 -and $cc.Samples[0].sm_clock_mhz -eq 2655.5 -and $cc.Samples[0].memory_clock_mhz -eq 14001
}
$cn = Read-BoardPowerSamples -Lines @((ClockLine 2000 '400' '[N/A]' '[Not Supported]'), (ClockLine 2250 '410' '[N/A]' '[Not Supported]'))
$cnb = Get-BoardPowerWindow -Samples $cn.Samples -Windows @((Window 1000 3000))
Test-That 'a card that answers no clock: the clocks absent with the reason, the watts and the rest standing' {
  $cnb.absent -eq '' -and $cnb.watts.median -eq 405 -and $cnb.util_pct.median -eq 97 -and $cnb.memory_mib.median -eq 12000 -and
  $null -eq $cnb.sm_clock_mhz -and $null -eq $cnb.memory_clock_mhz -and $cnb.clocks_absent -eq 'clocks.sm reads [N/A] and clocks.mem reads [Not Supported] on this card'
}
$odd = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((ClockLine 2000 '400' '2730 MHz' ''))).Samples -Windows @((Window 1000 3000))
Test-That 'a clock''s column that is no number is reported by its own text, an empty one as nothing' {
  $odd.watts.median -eq 400 -and $null -eq $odd.sm_clock_mhz -and $null -eq $odd.memory_clock_mhz -and
  $odd.clocks_absent -eq 'clocks.sm reads 2730 MHz and clocks.mem reads nothing on this card'
}
$c1b = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((ClockLine 2000 '400' '2600' '[N/A]'), (ClockLine 2250 '400' '[N/A]' '[N/A]'))).Samples -Windows @((Window 1000 3000))
Test-That 'one clock answered and one not: the answered one stands with its own count, the other named' {
  $c1b.sm_clock_mhz.median -eq 2600 -and $c1b.sm_clock_mhz.count -eq 1 -and $c1b.count -eq 2 -and $null -eq $c1b.memory_clock_mhz -and
  $c1b.clocks_absent -eq 'clocks.mem reads [N/A] on this card'
}
$cpb = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((ClockLine 2000 '[N/A]' '2600' '14001'))).Samples -Windows @((Window 1000 3000))
Test-That 'a board that reads [N/A] for power keeps its clocks' {
  $cpb.absent -match 'power\.draw reads \[N/A\]' -and $null -eq $cpb.watts -and $cpb.sm_clock_mhz.median -eq 2600 -and $cpb.clocks_absent -eq ''
}
# The stop can cut a file's last line short. It loses its end, so its watts are whole; the last figure
# may be a part of one (26 of 2600), so neither clock is read from it.
$cut = Read-BoardPowerSamples -Lines @((ClockLine 2000 '400' '2600' '14001'), "$(Line 2250 '410'), 26", (Line 2500 '420'))
Test-That 'a line cut short in the clock columns keeps its watts, and its clocks are absent' {
  $cut.Samples.Count -eq 3 -and -not $cut.Said -and $cut.Samples[1].watts -eq 410 -and $cut.Samples[1].util_pct -eq 97 -and $cut.Samples[1].memory_mib -eq 12000 -and
  $null -eq $cut.Samples[1].sm_clock_mhz -and $null -eq $cut.Samples[1].memory_clock_mhz -and
  $cut.Samples[2].watts -eq 420 -and $null -eq $cut.Samples[2].sm_clock_mhz -and $null -eq $cut.Samples[2].memory_clock_mhz
}
$cutb = Get-BoardPowerWindow -Samples $cut.Samples -Windows @((Window 1000 3000))
Test-That 'the clocks are reduced over the lines that have them, their count saying how many' {
  $cutb.count -eq 3 -and $cutb.watts.median -eq 410 -and $cutb.watts.count -eq 3 -and $cutb.sm_clock_mhz.median -eq 2600 -and $cutb.sm_clock_mhz.p10 -eq 2600 -and
  $cutb.sm_clock_mhz.count -eq 1 -and $cutb.memory_clock_mhz.median -eq 14001 -and $cutb.memory_clock_mhz.count -eq 1 -and $cutb.clocks_absent -eq ''
}
# Not wanted, only known: with all six columns there, nothing on the line says its last figure is a part
# of one. A four-column file's last column, the memory in use, has always been read so.
$inLast = Read-BoardPowerSamples -Lines @((ClockLine 2000 '400' '2600' '14001'), (ClockLine 2250 '410' '2620' '1400'))
$inLast4 = Read-BoardPowerSamples -Lines @((Line 2000 '400'), (Line 2250 '410' '97' '120'))
Test-That 'known limit: a cut inside the last column is not seen and a part of the memory clock is read' {
  $inLast.Samples.Count -eq 2 -and -not $inLast.Said -and $inLast.Samples[1].watts -eq 410 -and $inLast.Samples[1].util_pct -eq 97 -and
  $inLast.Samples[1].memory_mib -eq 12000 -and $inLast.Samples[1].sm_clock_mhz -eq 2620 -and $inLast.Samples[1].memory_clock_mhz -eq 1400 -and
  $inLast4.Samples.Count -eq 2 -and $inLast4.Samples[1].watts -eq 410 -and $inLast4.Samples[1].memory_mib -eq 120
}
$allCut = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((ClockLine 1000 '300' '2600' '14001'), "$(Line 2000 '400'), 26")).Samples -Windows @((Window 1000 3000))
Test-That 'a window whose every line is cut short: the watts, and the clocks absent saying so' {
  $allCut.count -eq 1 -and $allCut.watts.median -eq 400 -and $allCut.absent -eq '' -and $null -eq $allCut.sm_clock_mhz -and $null -eq $allCut.memory_clock_mhz -and
  $allCut.clocks_absent -eq 'every line inside the measured frames is cut short of its clock columns'
}
$short = Read-BoardPowerSamples -Lines @((ClockLine 2000 '400' '2600' '14001'), ((Line 2250 '999') -replace ', 12000$', ''))
Test-That 'a line of three columns is no sample, as before the clocks, and is kept for the reason' { $short.Samples.Count -eq 1 -and $short.Said -match '999, 97$' }
$strict = Read-BoardPowerSamples -Lines @((Line 2000 '400'), "$(Line 2250 '999'), 26", (ClockLine 2500 '999' '2600' '14001'))
Test-That 'a file of four columns stays as strict as it was: a line of five or six is no sample' {
  $strict.Samples.Count -eq 1 -and $strict.Samples[0].watts -eq 400 -and $strict.Said -match '999, 97, 12000, 26$'
}
Test-That 'nothing read at all: the clocks carry the block''s own reason, never a zero' {
  $none = @((Get-BoardPowerWindow -Samples $clocked.Samples -Windows @((Window 1000 1500))), (Get-BoardPowerWindow -Samples $clocked.Samples -Windows @()),
            (Get-BoardPowerWindow -Samples $clocked.Samples -Windows @((Window 20000 22000))), (Get-BoardPowerWindow -Samples @() -Windows @((Window 0 2000)) -Said 'No devices were found'),
            (Get-BoardPowerWindow -Samples @() -Absent 'the sampler is off'))
  $none.Count -eq 5 -and @($none | Where-Object { -not $_.absent -or $_.clocks_absent -cne $_.absent -or $null -ne $_.sm_clock_mhz -or $null -ne $_.memory_clock_mhz }).Count -eq 0
}

Write-Host 'the link beside the watts (R227)'
# Twelve seconds of `nvidia-smi dmon -s pucvmt -o DT -d 1` recorded beside a flight on 2026-11-30:
# the sampler's own form (`-s t`) has fewer columns, and both are read by the header's names. Its
# header comes twice and its clock skips a second, as dmon's does.
$dmon = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'testdata/dmon-link.txt'))
$link = Read-BoardLinkSamples -Lines $dmon -OffsetMinutes 0
$l0 = [DateTimeOffset]::new(2026, 11, 30, 15, 23, 0, [TimeSpan]::Zero).ToUnixTimeMilliseconds()
Test-That 'every row of the recording is a sample, its columns found by name, the headers none' {
  $link.Samples.Count -eq 10 -and -not $link.Said -and $link.Samples[0].UnixMs -eq ($l0 + 12000) -and
  $link.Samples[0].rx_mb_s -eq 348 -and $link.Samples[0].tx_mb_s -eq 8 -and
  $link.Samples[4].UnixMs -eq ($l0 + 16000) -and $link.Samples[4].rx_mb_s -eq 67 -and $link.Samples[4].tx_mb_s -eq 111
}
# From 14 s to 21 s: the stamps 14, 15, 16, 18, 19 and 20, whose whole seconds lie inside it.
$lw = Get-BoardLinkWindow -Samples $link.Samples -Windows @([pscustomobject]@{ repeat = 0; start_unix_ms = $l0 + 14000; end_unix_ms = $l0 + 21000 })
Test-That 'a window''s whole seconds are reduced as the watts are' {
  $lw.count -eq 6 -and -not $lw.absent -and $lw.rx_mb_s.median -eq 364.5 -and $lw.rx_mb_s.p10 -eq 69 -and
  $lw.rx_mb_s.p90 -eq 696.5 -and $lw.tx_mb_s.median -eq 92.5
}
$lp = Get-BoardLinkWindow -Samples $link.Samples -Windows @([pscustomobject]@{ repeat = 0; start_unix_ms = $l0 + 14001; end_unix_ms = $l0 + 20999 })
Test-That 'a second the window only partly holds is left out at both ends' { $lp.count -eq 4 }
$own = Read-BoardLinkSamples -OffsetMinutes 0 -Lines @('#Date       Time        gpu  rxpci  txpci', '#YYYYMMDD   HH:MM:SS    Idx   MB/s   MB/s',
  ' 20261130   15:23:14      0   1180    971', ' 20261130   15:23:15      0      -      -')
$ow = Get-BoardLinkWindow -Samples $own.Samples -Windows @([pscustomobject]@{ repeat = 0; start_unix_ms = $l0 + 14000; end_unix_ms = $l0 + 16000 })
Test-That 'the sampler''s own columns read the same way, and a - is no number' {
  $own.Samples.Count -eq 2 -and $null -eq $own.Samples[1].rx_mb_s -and $ow.count -eq 2 -and $ow.rx_mb_s.count -eq 1 -and
  (Format-BoardLink $ow) -eq 'to the card 1,180 MB/s (1,180-1,180), from it 971 (971-971), n 2'
}
$ls = Read-BoardLinkSamples -OffsetMinutes 0 -Lines @('No devices were found')
Test-That 'no card, no column and no window: absent with the reason, never a zero' {
  (Get-BoardLinkWindow -Samples $ls.Samples -Windows @((Window 0 5000)) -Said $ls.Said).absent -eq 'nvidia-smi said: No devices were found' -and
  (Get-BoardLinkWindow -Samples @($own.Samples[1]) -Windows @([pscustomobject]@{ start_unix_ms = $l0; end_unix_ms = $l0 + 60000 })).absent -match 'no PCIe rate' -and
  (Get-BoardLinkWindow -Samples $link.Samples -Windows @()).absent -match 'no measured window'
}

# A scratch directory of the test's own, removed at the end.
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-board-power-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $scratch | Out-Null

$savedLink = $env:ENGINE_BOARD_LINK
try {
  $env:ENGINE_BOARD_LINK = ''
  $notAsked = Join-Path $scratch 'never-written.link.txt'
  Test-That 'the link sampler starts nothing and writes nothing unless it is asked for' {
    $null -eq (Start-BoardLinkSampler -Path $notAsked) -and @(Get-ChildItem -LiteralPath $scratch).Count -eq 0
  }
} finally { $env:ENGINE_BOARD_LINK = $savedLink }

Write-Host 'absent, with a reason'
$na = Get-BoardPowerWindow -Samples (Read-BoardPowerSamples -Lines @((Line 1000 '[N/A]'), (Line 1250 '[N/A]'))).Samples -Windows @((Window 0 2000))
Test-That 'a board that reads [N/A] for power is absent, its utilisation still read' { $na.absent -match '\[N/A\]' -and $null -eq $na.watts -and $na.util_pct.median -eq 97 }
$nocard = Read-BoardPowerSamples -Lines @('No devices were found')
$nc = Get-BoardPowerWindow -Samples $nocard.Samples -Windows @((Window 0 500)) -Said $nocard.Said
Test-That 'no card: absent, saying what nvidia-smi said' { $nc.absent -eq 'nvidia-smi said: No devices were found' -and $nc.count -eq 0 }
$nw = Get-BoardPowerWindow -Samples $samples -Windows @()
Test-That 'a summary with no measured window: absent, never the whole file' { $nw.absent -match 'no measured window' -and $null -eq $nw.watts }
$out = Get-BoardPowerWindow -Samples $samples -Windows @((Window 20000 21000))
Test-That 'no sample inside the window: absent, saying how many fell outside' { $out.absent -match 'no sample inside' -and $out.absent -match '25 outside' }
$saved = $env:PATH; $savedSmi = $env:ENGINE_BOARD_POWER_SMI
try {
  $env:ENGINE_BOARD_POWER_SMI = ''
  $env:PATH = ''
  $none = Start-BoardPowerSampler -Path (Join-Path $scratch 'never-written.csv')
  Test-That 'no nvidia-smi: nothing started, absent with the reason' { $null -eq $none.Process -and $none.Absent -eq 'no nvidia-smi on this machine' }
  Test-That 'and the summary block says so' { (Get-BoardPower -Sampler $none -Summary $null).absent -eq 'no nvidia-smi on this machine' }
  Stop-BoardPowerSampler $none
} finally { $env:PATH = $saved; $env:ENGINE_BOARD_POWER_SMI = $savedSmi }

$tag = [guid]::NewGuid().ToString('N').Substring(0, 12)
$smi = Join-Path $scratch "smi-stub-$tag.ps1"
@(
  '# The clock columns are written only where they are asked for, last (T275), as the real one does.'
  '$asked = "$args"'
  '$clocks = if ($asked -match ''memory\.used,clocks\.sm,clocks\.mem( |$)'') { '', 2670, 14001'' } else { '''' }'
  '$i = 0'
  '# Bounded, so a sampler that nothing stops (the job object broken) still ends by itself.'
  'while ($i -lt 1200) {'
  '  $now = (Get-Date).ToString(''yyyy/MM/dd HH:mm:ss.fff'', [Globalization.CultureInfo]::InvariantCulture)'
  '  [Console]::Out.WriteLine(("$now, {0}, 88, 2048{1}" -f (300 + ($i % 3)), $clocks))'
  '  [Console]::Out.Flush(); $i++'
  '  Start-Sleep -Milliseconds 50'
  '}'
) | Set-Content $smi
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
# The stand-ins still alive: CIM on Windows; elsewhere Get-Process, whose CommandLine PowerShell 7
# reads from /proc (CimCmdlets exists on Windows only).
function Get-Stubs([string]$like = "*smi-stub-$tag*") {
  if ($IsWin) { return @(Get-CimInstance Win32_Process -Filter "Name like 'pwsh%'" -ErrorAction SilentlyContinue | Where-Object { "$($_.CommandLine)" -like $like }) }
  @(Get-Process -Name pwsh -ErrorAction SilentlyContinue | Where-Object { "$($_.CommandLine)" -like $like })
}
# A second stand-in that ends by itself within three seconds, for the case that must see a sampler
# left unheld: nothing it starts outlives the test even with the mend taken out.
$shortSmi = Join-Path $scratch "smi-short-$tag.ps1"
(Get-Content $smi) -replace '1200', '60' | Set-Content $shortSmi

try {
  $env:ENGINE_BOARD_POWER_SMI = $smi
  Write-Host 'a sampler started and stopped'
  $csv = Join-Path $scratch 'run.power.csv'
  $sampler = Start-BoardPowerSampler -Path $csv
  # The window is closed by the lines it needs, not by a clock: a loaded machine (a Linux container
  # beside a night's builds, T253's run) took the stand-in's pwsh past a 2.5 s window before its first
  # line. The window opens once the stand-in has written a line, and closes once eight lines are on
  # disk stamped past the window's first second (the reduction leaves that second out: the warm-up's
  # average); a line's stamp is taken before it is written, so every one counted is inside the
  # window. The wait is capped at a minute only so a stand-in that never writes cannot hold the suite.
  $stampsAfter = { param([long]$ms)
    try {
      $fs = [IO.File]::Open($csv, 'Open', 'Read', 'ReadWrite')
      try { $text = ([IO.StreamReader]::new($fs)).ReadToEnd() } finally { $fs.Dispose() }
    } catch { return 0 }
    @($text -split "`n" | Where-Object { $_ -match '^(\d{4}/\d\d/\d\d \d\d:\d\d:\d\d\.\d{3}),' -and
        ([DateTimeOffset][datetime]::ParseExact($Matches[1], 'yyyy/MM/dd HH:mm:ss.fff', [Globalization.CultureInfo]::InvariantCulture)).ToUnixTimeMilliseconds() -gt $ms }).Count
  }
  $waitStamps = { param([long]$ms, [int]$n) $sw = [Diagnostics.Stopwatch]::StartNew(); while ((& $stampsAfter $ms) -lt $n -and $sw.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 50 } }
  & $waitStamps 0 1
  $from = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()
  & $waitStamps ($from + 1000) 8
  $to = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()
  Stop-BoardPowerSampler $sampler
  Test-That 'it started, and is gone once stopped' { $null -ne $sampler.Process -and $sampler.Process.HasExited -and -not $sampler.Absent }
  Test-That 'the offset its stamps are written in is kept beside them' { [int](Get-Content "$csv.offset") -eq [int][DateTimeOffset]::Now.Offset.TotalMinutes }
  $block = Get-BoardPower -Sampler $sampler -Summary ([pscustomobject]@{ measured = @([pscustomobject]@{ repeat = 0; start_unix_ms = $from; end_unix_ms = $to }) })
  Test-That 'its lines are in the run''s folder and reduce over the window' { (Test-Path $csv) -and $block.count -ge 5 -and $block.watts.median -ge 300 -and $block.watts.median -le 302 -and $block.util_pct.median -eq 88 }
  Test-That 'the sampler asks for both clocks, and they reduce over the same window (T275)' {
    $block.sm_clock_mhz.median -eq 2670 -and $block.memory_clock_mhz.median -eq 14001 -and $block.sm_clock_mhz.count -eq $block.count -and -not $block.clocks_absent
  }
  Stop-BoardPowerSampler $sampler
  Test-That 'stopping twice is harmless' { $sampler.Process.HasExited }

  Write-Host 'the link''s sampler ends by its own count (R227)'
  # A stand-in that keeps its rows back until its count is reached, as a program with a buffered
  # output does: ended in mid-round it would print none of them. It notes each round as it begins,
  # so the stop below lands inside the second one, whatever the machine's load.
  $rounds = Join-Path $scratch 'rounds.txt'
  $linkSmi = Join-Path $scratch "smi-stub-$tag-link.ps1"
  @(
    '$n = [int]$args[[array]::IndexOf($args, ''-c'') + 1]'
    "[IO.File]::AppendAllText('$($rounds -replace "'", "''")', 'round' + [Environment]::NewLine)"
    '$rows = @(for ($i = 0; $i -lt $n; $i++) {'
    '  Start-Sleep -Milliseconds 300'
    '  '' {0}      0   {1}      8'' -f (Get-Date).ToString(''yyyyMMdd   HH:mm:ss'', [Globalization.CultureInfo]::InvariantCulture), (100 + $i)'
    '})'
    '''#Date       Time        gpu  rxpci  txpci'''
    '''#YYYYMMDD   HH:MM:SS    Idx   MB/s   MB/s'''
    '$rows'
    'exit 0'
  ) | Set-Content $linkSmi
  $begun = { if (Test-Path -LiteralPath $rounds) { @(Get-Content -LiteralPath $rounds).Count } else { 0 } }
  $linkFile = Join-Path $scratch 'run.link.txt'
  try {
    $env:ENGINE_BOARD_POWER_SMI = $linkSmi
    $env:ENGINE_BOARD_LINK = '1'
    $from = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()
    $linker = Start-BoardLinkSampler -Path $linkFile
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ((& $begun) -lt 2 -and $sw.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 50 }
    Stop-BoardPowerSampler $linker
  } finally { $env:ENGINE_BOARD_POWER_SMI = $smi; $env:ENGINE_BOARD_LINK = $savedLink }
  $to = [DateTimeOffset]::Now.ToUnixTimeMilliseconds()
  $ran = & $begun
  $wide = [pscustomobject]@{ measured = @([pscustomobject]@{ repeat = 0; start_unix_ms = $from - 5000; end_unix_ms = $to + 5000 }) }
  $linked = Get-BoardLink -Sampler $linker -Summary $wide
  Test-That 'stopped in mid-round it leaves by itself, not ended by the tool' {
    -not $linker.Absent -and $linker.Process.HasExited -and $linker.Process.ExitCode -eq 0 -and (Get-Stubs).Count -eq 0
  }
  Test-That 'and its file holds whole rounds, the one under way at the stop included' {
    $ran -ge 2 -and -not $linked.absent -and $linked.count -eq 5 * $ran -and $linked.rx_mb_s.median -eq 102 -and $linked.tx_mb_s.median -eq 8
  }
  Test-That 'the stop file and the loop''s own output are gone' { -not (Test-Path "$linkFile.stop") -and -not (Test-Path "$linkFile.out") }

  if ($IsWin) {
    Write-Host 'a tool that ends without its finally'
    # The child starts a sampler and leaves at once through Environment.Exit, which runs no
    # `finally`: the job object is what takes the sampler with it.
    $child = Join-Path $scratch 'abrupt.ps1'
    @(
      "Import-Module '$(Join-Path $PSScriptRoot 'lib/BoardPower.psm1')' -Force"
      "`$s = Start-BoardPowerSampler -Path '$(Join-Path $scratch 'abrupt.power.csv')'"
      'Start-Sleep -Milliseconds 700'
      '[Environment]::Exit(0)'
    ) | Set-Content $child
    # Its output goes to files and only the process is waited for: the sampler inherits the child's
    # output, and a call that reads a pipe to its end would wait for the sampler and hide it.
    $abrupt = Start-TestChild -Script $child -Log (Join-Path $scratch 'abrupt.log')
    $null = $abrupt.WaitForExit(120000)
    Start-Sleep -Milliseconds 500
    Test-That 'the sampler is gone with the tool that started it' { (Test-Path (Join-Path $scratch 'abrupt.power.csv')) -and (Get-Stubs).Count -eq 0 }

    Write-Host 'a sampler no job object will hold'
    # ENGINE_BOARD_POWER_TEST_NO_JOB stands in for a job the system refused; the stand-in here ends
    # by itself within three seconds, so the case leaves nothing running even when it fails.
    $env:ENGINE_BOARD_POWER_SMI = $shortSmi
    $env:ENGINE_BOARD_POWER_TEST_NO_JOB = '1'
    try { $unheld = Start-BoardPowerSampler -Path (Join-Path $scratch 'unheld.power.csv') } finally { $env:ENGINE_BOARD_POWER_TEST_NO_JOB = ''; $env:ENGINE_BOARD_POWER_SMI = $smi }
    $alive = @(Get-Stubs "*smi-short-$tag*").Count
    Test-That 'is stopped at once and reported absent with the reason, never run unheld' {
      $unheld.Absent -match 'could not be held in a job object' -and $null -ne $unheld.Process -and $unheld.Process.HasExited -and $alive -eq 0 -and
      (Get-BoardPower -Sampler $unheld -Summary $null).absent -match 'job object'
    }
  }

  Write-Host 'tools/flythrough.ps1 with the watts'
  # A stand-in engine-view: flies, then prints a summary with one measured window. With a sampler
  # beside it the window is closed by the lines it needs and not by a clock, as the sampler's own
  # case above is. It used to fly three seconds and call its last two the window, which needs the
  # stand-in sampler's pwsh to start within about two and a half seconds of the tool asking for it:
  # at batch 86's gate, three suites side by side, one copy of this test found the flight over
  # before its sampler had five lines in the window. ENGINE_BOARD_POWER_TEST_VIEW_CSV is this
  # test's own hook, read by the stand-in alone and by no tool: the file the flight's sampler
  # writes. The window opens once that file has a line and closes once eight are on disk stamped
  # past its first second (which the reduction leaves out), each wait capped at a minute. With no
  # sampler (the hook empty) it flies three seconds and the window is its last two. With
  # `--benchmark <file>` (frame-budget's flights) it writes the summary there too.
  $view = Join-Path $scratch 'view-stub.ps1'
  @(
    '$csv = $env:ENGINE_BOARD_POWER_TEST_VIEW_CSV'
    '$now = { [DateTimeOffset]::Now.ToUnixTimeMilliseconds() }'
    '$after = { param([long]$ms)'
    '  try {'
    '    $fs = [IO.File]::Open($csv, ''Open'', ''Read'', ''ReadWrite'')'
    '    try { $text = ([IO.StreamReader]::new($fs)).ReadToEnd() } finally { $fs.Dispose() }'
    '  } catch { return 0 }'
    '  @($text -split "`n" | Where-Object { $_ -match ''^(\d{4}/\d\d/\d\d \d\d:\d\d:\d\d\.\d{3}),'' -and'
    '      ([DateTimeOffset][datetime]::ParseExact($Matches[1], ''yyyy/MM/dd HH:mm:ss.fff'', [Globalization.CultureInfo]::InvariantCulture)).ToUnixTimeMilliseconds() -gt $ms }).Count'
    '}'
    '$wait = { param([long]$ms, [int]$n) $sw = [Diagnostics.Stopwatch]::StartNew(); while ((& $after $ms) -lt $n -and $sw.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 50 } }'
    'if ($csv) { & $wait 0 1; $start = & $now; & $wait ($start + 1000) 8; $end = & $now }'
    'else { Start-Sleep -Milliseconds 3000; $end = & $now; $start = $end - 2000 }'
    '$s = [ordered]@{ format = ''engine.flythrough.v1''; views = ''single''; frames = 10; repeats = 1; quiet = $true; device = ''Test GPU 9000'''
    '  gpu_ms = @{ total = @{ median = 2.0; p95 = 2.1; p99 = 2.2 }; cull = @{ median = 0.1 }; hw = @{ median = 0.5 }; sw = @{ median = 0.0 }; hiz = @{ median = 0.0 }; resolve = @{ median = 1.0 }; rt = @{ median = 0.0 } }'
    '  visible_pairs = @{ median = 10 }; measured = @(@{ repeat = 0; start_unix_ms = $start; end_unix_ms = $end }) }'
    '$line = $s | ConvertTo-Json -Depth 6 -Compress'
    '$i = [array]::IndexOf($args, ''--benchmark''); if ($i -ge 0) { $line | Set-Content $args[$i + 1] }'
    '$line'
    'exit 0'
  ) | Set-Content $view
  $flyOut = Join-Path $scratch 'fly'
  $env:ENGINE_BOARD_POWER_TEST_VIEW_CSV = Join-Path $flyOut 'substitute-640x360-occlusion-on.power.csv'
  $savedFlyLock = $env:ENGINE_GPU_LOCK
  try {
    $env:ENGINE_GPU_LOCK = Join-Path $scratch 'fly-gpu.lock'   # the tool takes the lock itself (T523)
    $null = Invoke-TestScript (Join-Path $PSScriptRoot 'flythrough.ps1') -Exe $view -Resolutions 640x360 -Occlusion on -WaitQuiet 0 -Out $flyOut
    $code = $LASTEXITCODE
  } finally { $env:ENGINE_BOARD_POWER_TEST_VIEW_CSV = ''; $env:ENGINE_GPU_LOCK = $savedFlyLock }
  $summary = @(Get-Content (Join-Path $flyOut 'summary.json') -Raw | ConvertFrom-Json)[0]
  Test-That 'the run succeeds and its summary carries the watts of its measured frames' {
    $code -eq 0 -and $summary.board_power.count -ge 5 -and $summary.board_power.watts.median -ge 300 -and -not $summary.board_power.absent
  }
  Test-That 'and the clocks beside them (T275)' { $summary.board_power.sm_clock_mhz.median -eq 2670 -and $summary.board_power.memory_clock_mhz.median -eq 14001 -and $summary.board_power.clocks_absent -eq '' }
  Test-That 'the samples are kept beside the run' { Test-Path (Join-Path $flyOut 'substitute-640x360-occlusion-on.power.csv') }
  Test-That 'the table has the column' { (Get-Content (Join-Path $flyOut 'summary.md') -Raw) -match '\| 30[0-2] W \(30[0-2]-30[0-2]\), 88 %, n \d+ \|' }
  Test-That 'and no sampler outlives the script' { (Get-Stubs).Count -eq 0 }

  Write-Host 'tools/frame-budget.ps1 with the watts'
  # A kept flight re-read: its summary's window and its sampler file, beside the budget file the
  # frame-budget tests write the same way.
  $budget = [pscustomobject]@{
    format = 'engine.frame-budgets.v2'
    machine = [pscustomobject]@{ device = 'Test GPU 9000'; name = 'the test machine'; preset = 'msvc-release' }
    tolerance = [pscustomobject]@{
      gpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 10; ms = 0.05 }; p99 = [pscustomobject]@{ pct = 20; ms = 0.1 } }
      cpu = [pscustomobject]@{ median = [pscustomobject]@{ pct = 25; ms = 0.1 }; p99 = [pscustomobject]@{ pct = 50; ms = 0.5 } }
    }
    runs = @([pscustomobject]@{
      id = 'scene-1080p'; scene = 'content/test-scenes/x/scene.json'; path = 'content/test-scenes/x/camera-path.json'
      width = 1920; height = 1080; views = 'single'; repeat = 1; warmup = 30; args = @()
      budgets = [pscustomobject]@{ locked = [pscustomobject]@{
        gpu_ms = [pscustomobject]@{ total = [pscustomobject]@{ median = 2.0; p99 = 4.0 } }
        baseline = [pscustomobject]@{ date = '2026-11-30'; by = 'test'; reason = 'the test''s own' } } }
    })
  }
  $budgetFile = Join-Path $scratch 'budgets.json'
  $budget | ConvertTo-Json -Depth 12 | Set-Content $budgetFile
  $kept = Join-Path $scratch 'kept'
  New-Item -ItemType Directory -Force -Path $kept | Out-Null
  $keptSummary = [pscustomobject]@{
    format = 'engine.flythrough.v1'; device = 'Test GPU 9000'; quiet = $true; identity = 'abc'; frames = 100; repeats = 1
    gpu_ms = [pscustomobject]@{ total = [pscustomobject]@{ median = 2.0; p99 = 4.0 } }
    machine_state = [pscustomobject]@{ start = [pscustomobject]@{ cpu_others_pct = 3.0; gpu_util_pct = 2; session_locked = $true }; end = [pscustomobject]@{ cpu_others_pct = 4.0; gpu_util_pct = 5; session_locked = $true } }
    measured = @((Window 1000 3250 0))
  }
  $keptSummary | ConvertTo-Json -Depth 12 -Compress | Set-Content (Join-Path $kept 'scene-1080p.jsonl')
  $lines | Set-Content (Join-Path $kept 'scene-1080p.power.csv')
  $said = (Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $kept -Out (Join-Path $scratch 'kept-report')).Out
  $report = Get-Content (Join-Path $scratch 'kept-report/report.md') -Raw
  Test-That 'the verdict is the milliseconds'' alone, and the watts are said beside it' { $LASTEXITCODE -eq 0 -and $said -match 'board power \(recorded, no limit\): 465 W \(445-485\)' }
  Test-That 'the report has the watts as a column held to no limit' { $report -match '\| scene-1080p \| pass \| 465\.0 \| 445\.0 \| 485\.0 \| 97 \| 6 \| \|' }
  Test-That 'and report.json carries the block as numbers' {
    $j = @(Get-Content (Join-Path $scratch 'kept-report/report.json') -Raw | ConvertFrom-Json)[0]
    $j.BoardPower.watts.median -eq 465 -and $j.BoardPower.count -eq 6
  }
  Test-That 'a flight kept from before the clocks re-reads with them absent, and its report as it was (T275)' {
    $j = @(Get-Content (Join-Path $scratch 'kept-report/report.json') -Raw | ConvertFrom-Json)[0]
    $null -eq $j.BoardPower.sm_clock_mhz -and $j.BoardPower.clocks_absent -match 'no clock columns' -and $report -notmatch 'clock columns'
  }
  Remove-Item (Join-Path $kept 'scene-1080p.power.csv')
  $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -FromSummaries $kept -Out (Join-Path $scratch 'kept-report-2')
  Test-That 'a flight with no sampler file is reported absent, and still judged' {
    $LASTEXITCODE -eq 0 -and (Get-Content (Join-Path $scratch 'kept-report-2/report.md') -Raw) -match 'absent: no sampler file beside the run'
  }

  Write-Host 'tools/frame-budget.ps1 flies without the sampler unless ENGINE_BOARD_POWER=1'
  # Two flights of the stand-in engine-view under a lock of the test's own: the budgets judge p99
  # frame times, and until T259's pairs the gate's flights are not sampled.
  $savedLock = $env:ENGINE_GPU_LOCK; $savedBp = $env:ENGINE_BOARD_POWER
  try {
    $env:ENGINE_GPU_LOCK = Join-Path $scratch 'gpu.lock'
    foreach ($mode in @('', '1')) {
      $env:ENGINE_BOARD_POWER = $mode
      $liveOut = Join-Path $scratch "live-$(if ($mode) { 'on' } else { 'off' })"
      $env:ENGINE_BOARD_POWER_TEST_VIEW_CSV = if ($mode) { Join-Path $liveOut 'scene-1080p.power.csv' } else { '' }
      $null = Invoke-TestScript (Join-Path $PSScriptRoot 'frame-budget.ps1') -Budget $budgetFile -Exe $view -AnyDevice -FrameCpu free -WaitQuiet 0 -Out $liveOut
      $j = @(Get-Content (Join-Path $liveOut 'report.json') -Raw | ConvertFrom-Json)[0]
      $stubs = (Get-Stubs).Count
      if (-not $mode) {
        Test-That 'by default a budget flight starts no sampler, and its block says why' {
          $j.BoardPower.absent -eq "not sampled: the budgets fly without the sampler until T259's pairs (ENGINE_BOARD_POWER=1 samples)" -and
          -not (Test-Path (Join-Path $liveOut 'scene-1080p.power.csv')) -and $stubs -eq 0
        }
      } else {
        Test-That 'with ENGINE_BOARD_POWER=1 the flight''s measured frames are sampled, and nothing outlives it' {
          -not $j.BoardPower.absent -and $j.BoardPower.count -ge 5 -and $j.BoardPower.watts.median -ge 300 -and $stubs -eq 0
        }
        Test-That 'and report.json carries their clocks (T275)' { $j.BoardPower.sm_clock_mhz.median -eq 2670 -and $j.BoardPower.memory_clock_mhz.median -eq 14001 }
      }
    }
  } finally { $env:ENGINE_GPU_LOCK = $savedLock; $env:ENGINE_BOARD_POWER = $savedBp; $env:ENGINE_BOARD_POWER_TEST_VIEW_CSV = '' }

  Write-Host 'tools/session-power.ps1 beside a session (T373)'
  # A stand-in session: it takes `--report <file>` as engine-view does and writes a version 5 report
  # whose `measured` is its frames' window, closed by the sampler's lines as the flight's stand-in
  # above is (the tool's sampler writes `<stem>.power.csv` beside the report). Its hooks are the
  # test's own and read by the stand-in alone: ENGINE_SESSION_POWER_TEST_MODE `summary` names the
  # window in the summary only (an offscreen flight's report), `none` names none, `off` waits for no
  # sampler line; ENGINE_SESSION_POWER_TEST_EXIT is its exit code.
  $session = Join-Path $scratch 'session-stub.ps1'
  @(
    '# The report as engine-view reads it: a relative one against where it was started ($PWD). A'
    '# relative name has no parent, and Join-Path refuses an empty one, so the samples would be looked'
    '# for nowhere (the join''s Linux red, 2026-12-14).'
    '$i = [array]::IndexOf($args, ''--report''); $report = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($args[$i + 1])'
    '$args | Set-Content ($report + ''.argv'')'
    '$csv =Join-Path (Split-Path -Parent $report) (([IO.Path]::GetFileNameWithoutExtension($report)) + ''.power.csv'')'
    '$mode = $env:ENGINE_SESSION_POWER_TEST_MODE'
    '$now = { [DateTimeOffset]::Now.ToUnixTimeMilliseconds() }'
    '$after = { param([long]$ms)'
    '  try {'
    '    $fs = [IO.File]::Open($csv, ''Open'', ''Read'', ''ReadWrite'')'
    '    try { $text = ([IO.StreamReader]::new($fs)).ReadToEnd() } finally { $fs.Dispose() }'
    '  } catch { return 0 }'
    '  @($text -split "`n" | Where-Object { $_ -match ''^(\d{4}/\d\d/\d\d \d\d:\d\d:\d\d\.\d{3}),'' -and'
    '      ([DateTimeOffset][datetime]::ParseExact($Matches[1], ''yyyy/MM/dd HH:mm:ss.fff'', [Globalization.CultureInfo]::InvariantCulture)).ToUnixTimeMilliseconds() -gt $ms }).Count'
    '}'
    '# A stand-in that never sees its sampler''s lines ends with 7, so the case fails on the code, the'
    '# same on every system, and never on whether a bounded stand-in sampler happened to outlast a'
    '# minute''s wait (which it did on Windows and not on Linux).'
    '$wait = { param([long]$ms, [int]$n) $sw = [Diagnostics.Stopwatch]::StartNew(); while ((& $after $ms) -lt $n -and $sw.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 50 }'
    '  if ((& $after $ms) -lt $n) { [Console]::Error.WriteLine(''session stub: no sampler line came in a minute''); exit 7 } }'
    'if ($mode -ne ''off'') { & $wait 0 1; $start = & $now; & $wait ($start + 1000) 8; $end = & $now }'
    'else { $end = & $now; $start = $end - 2000 }'
    '$window = @(@{ repeat = 0; start_unix_ms = $start; end_unix_ms = $end })'
    '$r = [ordered]@{ format = ''engine.view.report''; version = 5'
    '  frames = [ordered]@{ count = 120; median_ms = 16.5; p95_ms = 17.1; p99_ms = 18.0; worst_ms = 21.0; resolution_ms = 0.1 }'
    '  measured = $(if ($mode -eq ''summary'' -or $mode -eq ''none'') { @() } else { $window })'
    '  summary = $(if ($mode -eq ''summary'') { @{ frames = 120; measured = $window } } else { $null }) }'
    '$r | ConvertTo-Json -Depth 6 | Set-Content $report'
    'exit [int]$(if ($env:ENGINE_SESSION_POWER_TEST_EXIT) { $env:ENGINE_SESSION_POWER_TEST_EXIT } else { 0 })'
  ) | Set-Content $session
  $pwshExe = (Get-Process -Id $PID).Path
  $sessionTool = Join-Path $PSScriptRoot 'session-power.ps1'
  function Invoke-Session([string]$name, [string]$mode, [string[]]$extra = @()) {
    $env:ENGINE_SESSION_POWER_TEST_MODE = $mode
    try {
      # In-process with `&`, as a launcher calls it: an array of arguments does not pass `pwsh -File`.
      $said = & $sessionTool -Report (Join-Path $scratch "session/$name.json") -Command $pwshExe -ArgumentList (@('-NoProfile', '-File', $session) + $extra) *>&1 | Out-String
      $code = $LASTEXITCODE
    } finally { $env:ENGINE_SESSION_POWER_TEST_MODE = '' }
    $file = Join-Path $scratch "session/$name.power.json"
    $out = if (Test-Path $file) { Get-Content $file -Raw | ConvertFrom-Json } else { $null }
    [pscustomobject]@{ Code = $code; Said = $said; Out = $out; Report = Join-Path $scratch "session/$name.json" }
  }
  $walk = Invoke-Session 'walk' ''
  Test-That 'a session through the tool: its watts over its own frames, a median and a range beside its frame times' {
    $walk.Code -eq 0 -and $null -ne $walk.Out -and -not $walk.Out.board_power.absent -and $walk.Out.board_power.count -ge 5 -and
    $walk.Out.board_power.watts.median -ge 300 -and $walk.Out.board_power.watts.median -le 302 -and
    $walk.Out.board_power.watts.p10 -ge 300 -and $walk.Out.board_power.watts.p90 -le 302 -and
    $walk.Out.windows.source -eq 'report' -and $walk.Out.frames.median_ms -eq 16.5 -and $walk.Out.exit_code -eq 0
  }
  Test-That 'the samples are beside the report, the report as the session wrote it, and no sampler outlives it' {
    (Test-Path (Join-Path $scratch 'session/walk.power.csv')) -and
    -not ((Get-Content $walk.Report -Raw) -match 'board_power') -and (Get-Stubs).Count -eq 0
  }
  $flight = Invoke-Session 'flight' 'summary'
  Test-That 'a report naming no window of its own is read by its summary''s (an offscreen flight)' {
    $flight.Code -eq 0 -and $flight.Out.windows.source -eq 'summary' -and -not $flight.Out.board_power.absent -and $flight.Out.board_power.watts.median -ge 300
  }
  $bare = Invoke-Session 'bare' 'none'
  Test-That 'a report naming no window at all: absent, saying so' {
    $bare.Code -eq 0 -and $bare.Out.board_power.absent -match 'names no window' -and $null -eq $bare.Out.board_power.watts
  }
  $savedBp = $env:ENGINE_BOARD_POWER
  try {
    $env:ENGINE_BOARD_POWER = '0'; $env:ENGINE_SESSION_POWER_TEST_EXIT = '3'
    $off = Invoke-Session 'off' 'off'
  } finally { $env:ENGINE_BOARD_POWER = $savedBp; $env:ENGINE_SESSION_POWER_TEST_EXIT = '' }
  Test-That 'no sampler: absent with the reason, the session''s report as it wrote it, and its exit code passed on' {
    $off.Code -eq 3 -and $off.Out.exit_code -eq 3 -and $off.Out.board_power.absent -match 'sampler is off' -and
    -not (Test-Path (Join-Path $scratch 'session/off.power.csv')) -and (Test-Path $off.Report)
  }
  $other = Invoke-Session 'other' '' @('--report', (Join-Path $scratch 'session/elsewhere.json'))
  Test-That 'a command whose --report names another file is refused, and not run' {
    $other.Code -eq 2 -and $other.Said -match 'refused' -and -not (Test-Path (Join-Path $scratch 'session/elsewhere.json')) -and $null -eq $other.Out
  }
  # engine-view's flag table reads `--report <file>` and refuses `--report=<file>` as an unknown
  # argument (flags.cpp, parse_flags), so the tool passes the spaced form only (T373 review, c4).
  $argvSeen = @(Get-Content -LiteralPath "$($walk.Report).argv")
  $at = [Array]::IndexOf([string[]]$argvSeen, '--report')
  Test-That 'the tool adds --report and the file as two arguments, the one spelling engine-view reads' {
    $at -ge 0 -and $at + 1 -lt $argvSeen.Count -and [IO.Path]::GetFullPath($argvSeen[$at + 1]) -eq [IO.Path]::GetFullPath($walk.Report) -and
    @($argvSeen | Where-Object { $_ -like '--report=*' }).Count -eq 0
  }
  $eq = Invoke-Session 'equals' '' @("--report=$(Join-Path $scratch 'session/equals.json')")
  Test-That 'a --report=<file> among the arguments is refused, and the command not run' {
    $eq.Code -eq 2 -and -not (Test-Path "$($eq.Report).argv") -and $null -eq $eq.Out
  }
  # A command that cannot be started (T373 review, c2): exit 2 with the reason on stderr, no throw,
  # no sampler left. In its own pwsh, so stderr is the process's; no array of arguments is passed.
  $missing = Invoke-TestChild -Script $sessionTool -Arguments @('-Report', (Join-Path $scratch 'session/missing.json'), '-Command', "no-such-program-$tag") -HostPath $pwshExe
  Test-That 'a command that is not found: exit 2, the reason on stderr, no sampler left and no file' {
    $missing.Code -eq 2 -and $missing.Err -match 'not a program or a script' -and
    -not (Test-Path (Join-Path $scratch 'session/missing.power.json')) -and (Get-Stubs).Count -eq 0
  }
  # Relative paths are read against $PWD, where the session runs and writes (T373 review, c3); the
  # process's own directory stays where the test started.
  $here = Join-Path $scratch 'session-here'
  New-Item -ItemType Directory -Force -Path $here | Out-Null
  Push-Location -LiteralPath $here
  try {
    & $sessionTool -Report 'here.json' -Command $pwshExe -ArgumentList @('-NoProfile', '-File', $session, '--report', 'here.json') *>&1 | Out-Null
    $hereCode = $LASTEXITCODE
  } finally { Pop-Location }
  $hereOut = if (Test-Path (Join-Path $here 'here.power.json')) { Get-Content (Join-Path $here 'here.power.json') -Raw | ConvertFrom-Json } else { $null }
  Test-That 'from a changed location, a relative -Report and --report are one file in it, read where the session wrote it' {
    $hereCode -eq 0 -and $null -ne $hereOut -and $hereOut.report -eq (Join-Path $here 'here.json') -and
    $hereOut.windows.source -eq 'report' -and -not $hereOut.board_power.absent
  }
  Test-That 'no child was lost after the last check above' { $true }
} finally {
  $env:ENGINE_BOARD_POWER_SMI = $savedSmi
  Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
