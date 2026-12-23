#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/launch-image.ps1 (roadmap T308). Runs under CTest as `tools.launch_image`; no
  engine binary, no linker and no device.

.DESCRIPTION
  contents: over a PE image of three sections and a linker's map written here, whose every byte is
  known. The sections and the rest add up to the file; a symbol's bytes run to the next one's; two
  names of one address are counted once; a section's zeroed tail (no bytes in the file) is nobody's;
  an embedded module is found by its symbol and the resolve's are summed; bytes under no symbol have
  their row; and a map of another link, a map with no symbol and a file that is no image are refused.

  launch: over a stand-in for engine-view that writes a canned trace where `--startup-trace` says.
  Every place is launched as often as asked, the first launch apart from the later ones, the traces'
  `main` is what is printed, -Read's bytes are counted, and the copies are gone at the end.

      pwsh tools/launch-image.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot 'launch-image.ps1'
$root = Join-Path ([System.IO.Path]::GetTempPath()) ('engine-launch-image-tests-' + [guid]::NewGuid().ToString('N'))
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition, [scriptblock]$Seen = $null) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false; Write-Host "       threw: $($_.Exception.Message)" }
  if ($ok) { Write-Host "  ok   $what" } else {
    Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what)
    if ($Seen) { @(& $Seen) | ForEach-Object { Write-Host "       saw: $_" } }
  }
}
function Get-Lines([hashtable]$with) { @((& $tool @with | Out-String -Width 250) -split "`r?`n") }
function Get-Refusal([hashtable]$with) { try { [void](Get-Lines $with); '' } catch { $_.Exception.Message } }

New-Item -ItemType Directory -Path $root | Out-Null
try {
  # ---- an image: 0x400 bytes of headers, then .text 0x1000, .rdata 0x3000, .data 0x200 (0x800 in
  # memory), then 0x10 bytes after the last section: 0x4610 = 17,936 bytes.
  $stamp = 0x6571C2A5
  $bytes = [byte[]]::new(0x4610)
  $put = { param([int]$at, [byte[]]$what) [Array]::Copy($what, 0, $bytes, $at, $what.Length) }
  & $put 0 ([byte[]]@(0x4D, 0x5A))
  & $put 0x3C ([BitConverter]::GetBytes([int]0x80))
  & $put 0x80 ([byte[]]@(0x50, 0x45, 0, 0))
  & $put 0x86 ([BitConverter]::GetBytes([uint16]3))
  & $put 0x88 ([BitConverter]::GetBytes([uint32]$stamp))
  & $put 0x94 ([BitConverter]::GetBytes([uint16]0xF0))
  $table = 0x80 + 24 + 0xF0
  $n = 0
  foreach ($s in @(@('.text', 0x1000, 0x1000, 0x400), @('.rdata', 0x3000, 0x3000, 0x1400), @('.data', 0x800, 0x200, 0x4400))) {
    $at = $table + 40 * $n++
    & $put $at ([Text.Encoding]::ASCII.GetBytes($s[0]))
    & $put ($at + 8) ([BitConverter]::GetBytes([uint32]$s[1]))
    & $put ($at + 16) ([BitConverter]::GetBytes([uint32]$s[2]))
    & $put ($at + 20) ([BitConverter]::GetBytes([uint32]$s[3]))
  }
  $exe = Join-Path $root 'viewer.exe'
  [IO.File]::WriteAllBytes($exe, $bytes)
  $mapText = @'
 viewer

 Timestamp is 6571c2a5 (Thu Dec  7 08:03:33 2023)

 Preferred load address is 0000000140000000

 Start         Length     Name                   Class
 0001:00000000 00001000H .text$mn                CODE
 0002:00000000 00003000H .rdata                  DATA

  Address         Publics by Value              Rva+Base               Lib:Object

 0000:00000000       __guard_flags              0000000000000000     <absolute>
 0001:00000000       main                       0000000140001000 f   main.cpp.obj
 0001:00000400       ?draw@gfx@@YAXXZ           0000000140001400 f   engine_gfx:device.cpp.obj
 0001:00000400       ?same@gfx@@YAXXZ           0000000140001400 f i engine_other:folded.cpp.obj
 0002:00000100       ?k_visibility_resolve_spirv@shaders@engine@@3QBEB 0000000140002100     engine_shaders_gfx:visibility_resolve.spv.cpp.obj
 0002:00001100       ?k_visibility_resolve_rt_spirv@shaders@engine@@3QBEB 0000000140003100     engine_shaders_gfx:visibility_resolve_rt.spv.cpp.obj
 0002:00002900       ?k_motion_spirv@shaders@engine@@3QBEB 0000000140004900     engine_shaders_gfx:motion.spv.cpp.obj
 0003:00000000       ?g_table@@3PAHA            0000000140005000     engine_gfx:device.cpp.obj
 0003:00000400       ?g_zeroed@@3PAHA           0000000140005400     engine_gfx:device.cpp.obj

 entry point at        0001:00000000

 Static symbols

 0001:00000c00       helper                     0000000140001c00 f   engine_gfx:device.cpp.obj
'@
  $map = Join-Path $root 'viewer.map'
  [IO.File]::WriteAllText($map, $mapText)

  $c = Get-Lines @{ Command = 'contents'; Image = $exe; Map = $map }
  Test-That 'the sections and the rest add up to the file' {
    ($c -match '^viewer\.exe: 17,936 bytes$').Count -eq 1 -and ($c -match '^\s+4,096\s+22\.8%  \.text$').Count -eq 1 -and
    ($c -match '^\s+12,288\s+68\.5%  \.rdata$').Count -eq 1 -and ($c -match '^\s+512\s+2\.9%  \.data$').Count -eq 1 -and
    ($c -match '^\s+1,040\s+5\.8%  \(headers and what follows the sections\)$').Count -eq 1
  } { $c }
  # visibility_resolve 0x1000, visibility_resolve_rt 0x1800, motion 0x700 (to the section's end).
  Test-That 'the embedded modules are found by symbol, and the resolve''s are summed' {
    ($c -match '^\s+12,032\s+67\.1%  all 3 modules$').Count -eq 1 -and ($c -match '^\s+10,240\s+57\.1%  the material resolve''s 2 ').Count -eq 1 -and
    ($c -match '^\s+6,144\s+34\.3%  visibility_resolve_rt$').Count -eq 1
  } { $c }
  # engine_gfx: 0xC00 of .text (its static among them) and .data's 0x200 in the file, never its
  # zeroed 0x600; the folded name's library has none.
  Test-That 'a library has its symbols'' bytes in the file, a shared address once' {
    ($c -match '^\s+12,032\s+67\.1%  engine_shaders_gfx$').Count -eq 1 -and ($c -match '^\s+3,584\s+20\.0%  engine_gfx$').Count -eq 1 -and
    ($c -match '^\s+1,024\s+5\.7%  \(the executable''s own objects\)$').Count -eq 1 -and ($c -match 'engine_other').Count -eq 0
  } { $c }
  Test-That 'the bytes of a section under no symbol have a row' { ($c -match '^\s+256\s+1\.4%  \(in a section, under no symbol\)$').Count -eq 1 } { $c }
  $few = Get-Lines @{ Command = 'contents'; Image = $exe; Map = $map; Top = 1 }
  Test-That '-Top folds the rest into one row' { ($few -match '^\s+4,608\s+25\.7%  \(2 more\)$').Count -eq 1 } { $few }

  $other = Join-Path $root 'other.map'
  [IO.File]::WriteAllText($other, $mapText.Replace('6571c2a5', '6571c2a6'))
  $none = Join-Path $root 'none.map'
  [IO.File]::WriteAllText($none, " viewer`n")
  Test-That 'a map of another link is refused' { (Get-Refusal @{ Command = 'contents'; Image = $exe; Map = $other }) -match 'another link' }
  Test-That 'a map with no symbol is refused' { (Get-Refusal @{ Command = 'contents'; Image = $exe; Map = $none }) -match 'holds no symbol' }
  Test-That 'a file that is no image is refused' { (Get-Refusal @{ Command = 'contents'; Image = $map }) -match 'not a PE image' }

  # ---- launches of a stand-in: it copies a canned trace to the path after --startup-trace.
  $canned = Join-Path $root 'canned.json'
  [IO.File]::WriteAllText($canned, '{"traceEvents":[{"ph":"i","name":"main","ts":1234500.000,"args":{}}],"otherData":{"dropped":0}}')
  $bin = Join-Path $root 'bin'
  $one = Join-Path $root 'one'
  $two = Join-Path $root 'two'
  New-Item -ItemType Directory -Path $bin, $one, $two | Out-Null
  if ($IsWindows) {
    $stand = Join-Path $bin 'viewer.cmd'
    [IO.File]::WriteAllText($stand, "@copy /y `"$canned`" `"%~2`" >nul`r`n@exit /b 2`r`n")
  } else {
    $stand = Join-Path $bin 'viewer.sh'
    [IO.File]::WriteAllText($stand, "#!/bin/sh`ncp '$canned' `"`$2`"`nexit 2`n")
    & chmod +x $stand
  }
  $module = Join-Path $root 'module.spv'
  [IO.File]::WriteAllBytes($module, [byte[]]::new(5000))
  $json = Join-Path $root 'launches.json'
  $l = Get-Lines @{ Command = 'launch'; Image = $stand; At = @("system=$one", "work=$two"); Launches = 3; Read = @($module); Out = $json }
  Test-That 'each place has its first launch and its later ones, main from the trace' {
    ($l -match '^system\s+first launch\s+\d+\.\d\s+1234\.5$').Count -eq 1 -and ($l -match '^work\s+first launch\s+\d+\.\d\s+1234\.5$').Count -eq 1 -and
    ($l -match '^(system|work)\s+later, median\s+\d+\.\d\s+1234\.5\s').Count -eq 2 -and ($l -match '^(system|work)\s+CPU load').Count -eq 2
  } { $l }
  Test-That 'the files read once are timed and counted' { ($l -match '^(system|work)\s+read once\s+\d+\.\d ms for 1 files, 5,000 bytes$').Count -eq 2 } { $l }
  Test-That 'every launch is in the JSON, the places in turn' {
    $j = Get-Content -LiteralPath $json -Raw | ConvertFrom-Json
    @($j.launches).Count -eq 6 -and (@($j.launches.at) -join ' ') -ceq 'system work system work system work' -and (@($j.launches.launch) -join '') -ceq '112233'
  }
  Test-That 'the copies are gone' { @(Get-ChildItem -LiteralPath $one, $two).Count -eq 0 }
  Test-That 'a place that is no folder is refused' { (Get-Refusal @{ Command = 'launch'; Image = $stand; At = @("work=$root/absent") }) -match 'an existing folder' }
}
finally { Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue }

if ($failures.Count) {
  Write-Host "launch-image.Tests: $($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "launch-image.Tests: all $checks checks passed"
