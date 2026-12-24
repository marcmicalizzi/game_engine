<#
.SYNOPSIS
  Summarises a startup trace (`engine-view --startup-trace`, Chrome trace JSON) as tables, or
  compares two of them stage by stage.

.DESCRIPTION
  Prints, for one trace written by `profiling::write_chrome_trace` (docs/subsystems/profiling.md,
  "The startup trace"):
    - the events the trace dropped (a full buffer), the stretch before `main`, the last event's end,
      and the peak working set and private bytes the sampler saw;
    - every stage name aggregated: how many, their summed wall and CPU seconds, and the process's
      reads over them (all threads, so overlapping stages count a read more than once);
    - the longest stages (per-mesh stages left out, they are in the aggregate), in time order, with
      their thread, CPU and reads, and the working set and private GiB at their start and end;
    - each thread's share of one stage name (`-ByThread`, `mesh` by default): how many it ran, when
      it first started and last ended — which is how a stage that ran on one thread while the pool
      slept shows itself;
    - the milestones.

  **Every time printed counts from `main`** (T308), where the binary wrote its `main` milestone and
  began its first stage. The trace's own zero is the process's launch, and what lies between is the
  machine's (an executable's image scanned at its creation: T307), so it is printed once, on a line
  of its own, and is in no stage. A trace with no `main` in it counts from its own origin and says so.

  -Against <older trace> prints the pair instead: the two stretches before `main` apart, then the
  milestones and the stages by name of both, from `main`, and the difference (this trace less the
  older). A stage counts when it began by `nearby_stable`, or by the last milestone where that was
  never reached, so a walk after the load is in neither column. Stages nest and overlap, so a
  column of them adds up to nothing.

  Written for T73 (docs/experiments/load-v35-2026-11-08.md). The repository takes no Python.

.EXAMPLE
  tools/startup-trace-summary.ps1 -Trace out/startup.json -Top 30
.EXAMPLE
  tools/startup-trace-summary.ps1 -Trace out/after.json -Against out/before.json
#>
param(
  [Parameter(Mandatory = $true)][string]$Trace,
  [string]$Against = '',
  [int]$Top = 30,
  [string]$ByThread = 'mesh',
  [string[]]$PerItem = @('mesh', 'cluster read', 'generator inputs', 'source hash')
)
$ErrorActionPreference = 'Stop'
# One text on every machine (docs/ci/tool-output.md).
[cultureinfo]::CurrentCulture = [cultureinfo]::InvariantCulture

# A trace's events and its zero: `main`, in the trace's microseconds, or its own origin.
function Read-StartupTrace([string]$path) {
  $j = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $path).ProviderPath) | ConvertFrom-Json
  $marks = @($j.traceEvents | Where-Object { $_.ph -eq 'i' })
  $main = @($marks | Where-Object { $_.name -ceq 'main' }) | Select-Object -First 1
  [pscustomobject]@{
    Events = $j.traceEvents; Dropped = $j.otherData.dropped; Marks = $marks
    Stages = @($j.traceEvents | Where-Object { $_.ph -eq 'X' })
    HasMain = $null -ne $main; Zero = $(if ($null -ne $main) { [double]$main.ts } else { 0.0 })
  }
}
function Get-ZeroLine($t) {
  if ($t.HasMain) { 'before main: {0:N2} s from the launch, in no stage; every time below counts from main' -f ($t.Zero / 1e6) }
  else { 'no main milestone: every time below counts from the trace''s own origin' }
}

# The stages begun by the end of the load, by name: how many, the first one's start from the zero
# and their summed wall, in seconds.
function Get-LoadStages($t) {
  $ready = @($t.Marks | Where-Object { $_.name -ceq 'nearby_stable' }) | Select-Object -First 1
  $end = if ($null -ne $ready) { [double]$ready.ts } elseif ($t.Marks.Count) { ($t.Marks | Measure-Object ts -Maximum).Maximum } else { [double]::MaxValue }
  $by = @{}
  foreach ($e in $t.Stages) {
    if ($e.ts -gt $end) { continue }
    $s = $by[$e.name]
    if ($null -eq $s) { $s = $by[$e.name] = [pscustomobject]@{ N = 0; First = [double]::MaxValue; Wall = 0.0 } }
    $s.N++
    $s.First = [math]::Min($s.First, ($e.ts - $t.Zero) / 1e6)
    $s.Wall += $e.dur / 1e6
  }
  $by
}
function Format-Seconds($v) { if ($null -eq $v) { '-' } else { '{0:F2}' -f $v } }
function Format-Difference($new, $old) { if ($null -eq $new -or $null -eq $old) { '-' } else { '{0:+0.00;-0.00;0.00}' -f ($new - $old) } }

$t = Read-StartupTrace $Trace
if ($Against) {
  $o = Read-StartupTrace $Against
  if ($t.HasMain -ne $o.HasMain) { throw 'startup-trace-summary: one of the two traces has no main milestone, so the pair has no common zero' }
  "dropped events: $($t.Dropped), against $($o.Dropped)"
  if ($t.HasMain) {
    'before main: {0:N2} s, against {1:N2} s from the launch; in no row below, which count from main' -f ($t.Zero / 1e6), ($o.Zero / 1e6)
  } else { Get-ZeroLine $t }
  ''
  '--- milestones: s from the zero, this trace, the older one, the difference'
  $older = @{}
  foreach ($m in $o.Marks) { if (-not $older.ContainsKey($m.name)) { $older[$m.name] = ($m.ts - $o.Zero) / 1e6 } }
  $seen = @{}
  foreach ($m in $t.Marks) {
    if ($seen.ContainsKey($m.name)) { continue }
    $seen[$m.name] = $true
    $at = ($m.ts - $t.Zero) / 1e6
    '{0,9} {1,9} {2,9}  {3}' -f (Format-Seconds $at), (Format-Seconds $older[$m.name]), (Format-Difference $at $older[$m.name]), $m.name
  }
  foreach ($m in $o.Marks) {
    if ($seen.ContainsKey($m.name)) { continue }
    $seen[$m.name] = $true
    '{0,9} {1,9} {2,9}  {3}' -f '-', (Format-Seconds $older[$m.name]), '-', $m.name
  }
  ''
  "--- the $Top stage names longest in either, in time order: first start s (this, older), summed wall s (this, older, difference), how many (this, older)"
  $a = Get-LoadStages $t
  $b = Get-LoadStages $o
  $rows = foreach ($name in @(@($a.Keys) + @($b.Keys) | Sort-Object -Unique)) {
    $new = $a[$name]; $old = $b[$name]
    [pscustomobject]@{
      Name = $name; New = $new; Old = $old
      Longest = [math]::Max($(if ($new) { $new.Wall } else { 0.0 }), $(if ($old) { $old.Wall } else { 0.0 }))
      Start = $(if ($new) { $new.First } else { $old.First })
    }
  }
  $rows | Sort-Object Longest -Descending | Select-Object -First $Top | Sort-Object Start, Name | ForEach-Object {
    '{0,9} {1,9} {2,9} {3,9} {4,9} {5,7} {6,7}  {7}' -f (Format-Seconds $_.New.First), (Format-Seconds $_.Old.First),
      (Format-Seconds $_.New.Wall), (Format-Seconds $_.Old.Wall), (Format-Difference $_.New.Wall $_.Old.Wall),
      $(if ($_.New) { $_.New.N } else { 0 }), $(if ($_.Old) { $_.Old.N } else { 0 }), $_.Name
  }
  return
}

$ev = $t.Events
$zero = $t.Zero
"dropped events: $($t.Dropped)"
Get-ZeroLine $t
$names = @{}
$ev | Where-Object { $_.ph -eq 'M' } | ForEach-Object { $names[[int]$_.tid] = $_.args.name }
$mem = @($ev | Where-Object { $_.ph -eq 'C' -and $_.name -eq 'memory MiB' } | Sort-Object ts)
$memTs = [double[]]($mem | ForEach-Object { $_.ts })
function Get-MemAt([double]$ts) {
  if ($mem.Count -eq 0) { return '   n/a' }
  $i = [Array]::BinarySearch($memTs, $ts); if ($i -lt 0) { $i = (-bnot $i) - 1 }; if ($i -lt 0) { $i = 0 }
  $m = $mem[$i]; '{0,5:N1}/{1,5:N1}' -f ($m.args.working_set / 1024), ($m.args.private / 1024)
}
$x = $t.Stages
'last event end: {0:N1} s' -f ((($x | ForEach-Object { $_.ts + $_.dur } | Measure-Object -Maximum).Maximum - $zero) / 1e6)
if ($mem.Count -gt 0) {
  'peak working set {0:N2} GiB, peak private {1:N2} GiB' -f (($mem | ForEach-Object { $_.args.working_set } | Measure-Object -Maximum).Maximum / 1024),
    (($mem | ForEach-Object { $_.args.private } | Measure-Object -Maximum).Maximum / 1024)
}
''
'--- stages by name: count, summed wall s, summed CPU s, process reads GB over them'
$x | Group-Object name | ForEach-Object {
  [pscustomobject]@{
    name = $_.Name; n = $_.Count
    wall_s = [math]::Round((($_.Group | Measure-Object dur -Sum).Sum / 1e6), 1)
    cpu_s = [math]::Round((($_.Group | ForEach-Object { $_.args.cpu_ns } | Measure-Object -Sum).Sum / 1e9), 1)
    read_gb = [math]::Round((($_.Group | ForEach-Object { $_.args.read_bytes } | Measure-Object -Sum).Sum / 1e9), 2)
  }
} | Sort-Object wall_s -Descending | Format-Table -AutoSize | Out-String -Width 200
"--- the $Top longest stages, in time order: start s, wall s, thread, CPU s, read GB, WS/private GiB at start -> end"
$x | Where-Object { $_.name -notin $PerItem } | Sort-Object dur -Descending | Select-Object -First $Top | Sort-Object ts | ForEach-Object {
  $d = [string]$_.args.detail
  '{0,7:N1} {1,7:N1} {2,-9} {3,6:N1} {4,6:N2} {5} -> {6}  {7} {8}' -f (($_.ts - $zero) / 1e6), ($_.dur / 1e6), $names[[int]$_.tid],
    ($_.args.cpu_ns / 1e9), ($_.args.read_bytes / 1e9), (Get-MemAt $_.ts), (Get-MemAt ($_.ts + $_.dur)), $_.name,
    $d.Substring(0, [math]::Min(60, $d.Length))
}
''
"--- '$ByThread' by thread: count, first start s, last end s, summed wall s"
$x | Where-Object { $_.name -eq $ByThread } | Group-Object tid | Sort-Object { [int]$_.Name } | ForEach-Object {
  $g = $_.Group
  '{0,-9} {1,6} {2,8:N1} {3,8:N1} {4,8:N1}' -f $names[[int]$_.Name], $g.Count, ((($g.ts | Measure-Object -Minimum).Minimum - $zero) / 1e6),
    ((($g | ForEach-Object { $_.ts + $_.dur } | Measure-Object -Maximum).Maximum - $zero) / 1e6), (($g.dur | Measure-Object -Sum).Sum / 1e6)
}
''
'--- milestones'
$ev | Where-Object { $_.ph -eq 'i' } | ForEach-Object {
  '{0,7:N1} s  {1,-24} WS {2,7:N0} MiB  private {3,7:N0} MiB  read {4,7:N0} MiB' -f (($_.ts - $zero) / 1e6), $_.name, $_.args.working_set_mib, $_.args.private_mib, $_.args.read_mib
}
