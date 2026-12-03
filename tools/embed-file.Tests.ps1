#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for cmake/EmbedFile.cmake (roadmap F39). Runs under CTest as `tools.embed_file`.

.DESCRIPTION
  EmbedFile.cmake writes a shader's bytes as one string literal of `\xNN` escapes in pieces of 4,000
  bytes, whose own terminating zero is the file's last byte, or as a list of values when that byte is
  not zero (docs/ci/what-to-run.md, "Embedded SPIR-V: a module a translation unit"). A byte written
  wrong, a piece dropped or a size off by one compiles without a word: a short literal leaves the
  array's tail zero. So the writer is held here over fixtures it has to get right, by reading its
  output back to bytes and comparing them with the input: every byte value 0 to 255 (a `"`, a `\`, a
  `?` run that would be a trigraph, a zero inside), the piece boundaries (1, 2, 3,999, 4,000, 4,001,
  4,002 and 8,001 bytes), the list for a last byte that is not zero, the refusal of an empty file,
  the header's size and declaration, and that an output which already says exactly that is left
  alone (roadmap T183). The gfx case "embedded SPIR-V: each module is its build's file, byte for
  byte" holds what a compiler makes of it for the build's real modules.

      pwsh tools/embed-file.Tests.ps1 [-Cmake <cmake>]
#>
[CmdletBinding()]
param([string]$Cmake = 'cmake')

$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$Embed = Join-Path $Root 'cmake/EmbedFile.cmake'

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what) }
}

$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-embed-file-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $scratch | Out-Null

# Runs EmbedFile.cmake over <name>.bin with <bytes>; returns its exit code.
function Invoke-Embed([string]$name, [byte[]]$bytes) {
  $in = Join-Path $scratch "$name.bin"
  if ($null -ne $bytes) { [IO.File]::WriteAllBytes($in, $bytes) }
  & $Cmake "-DINPUT=$in" "-DOUTPUT=$scratch/$name.spv.h" "-DSOURCE=$scratch/$name.spv.cpp" `
    "-DINCLUDE=shaders/$name.spv.h" "-DSYMBOL=k_$($name)_spirv" -P $Embed 2>&1 | Out-Null
  return $LASTEXITCODE
}

# Reads <name>.spv.cpp back to the bytes a compiler makes of it, with how it was written.
function Read-Embedded([string]$name) {
  # CMake writes text files with the system's line ends.
  $lines = @((Get-Content -LiteralPath (Join-Path $scratch "$name.spv.cpp") -Raw) -split "`r?`n")
  $hex = [Text.StringBuilder]::new()
  $form = 'none'
  $pieces = 0
  $wellFormed = $true
  $longest = 0
  foreach ($l in $lines) {
    if ($l.StartsWith('"')) {
      $form = 'literal'
      $pieces++
      $longest = [Math]::Max($longest, $l.Length)
      # Nothing but `\xNN` between the quotes: no byte as itself, so no `"`, `\`, `?` or digit
      # can run into an escape or close the literal.
      if ($l -cnotmatch '^"(\\x[0-9a-f]{2})*"$') { $wellFormed = $false }
      foreach ($m in [regex]::Matches($l, '\\x([0-9a-f]{2})')) { [void]$hex.Append($m.Groups[1].Value) }
    } elseif ($l -cmatch '^0x') {
      $form = 'list'
      if ($l -cnotmatch '^(0x[0-9a-f]{2},)+$') { $wellFormed = $false }
      foreach ($m in [regex]::Matches($l, '0x([0-9a-f]{2}),')) { [void]$hex.Append($m.Groups[1].Value) }
    }
  }
  if ($form -eq 'literal') { [void]$hex.Append('00') }  # the literal's own terminator
  $h = $hex.ToString()
  $out = [byte[]]::new($h.Length / 2)
  for ($i = 0; $i -lt $out.Length; $i++) { $out[$i] = [Convert]::ToByte($h.Substring(2 * $i, 2), 16) }
  [pscustomobject]@{ Bytes = $out; Form = $form; Pieces = $pieces; WellFormed = $wellFormed; Longest = $longest
    Text = ($lines -join "`n") }
}

function Test-SameBytes([byte[]]$a, [byte[]]$b) {
  if ($a.Length -ne $b.Length) { return $false }
  for ($i = 0; $i -lt $a.Length; $i++) { if ($a[$i] -ne $b[$i]) { return $false } }
  return $true
}

# A file of <size> bytes from a fixed seed, its last byte <last>.
function New-Bytes([int]$size, [int]$last, [int]$seed) {
  $b = [byte[]]::new($size)
  ([Random]::new($seed)).NextBytes($b)
  $b[$size - 1] = [byte]$last
  return , $b
}

try {
  Write-Host 'every byte value, as a literal'
  # 0 to 255, a trigraph's `??=` and `??/`, then the terminating zero: 262 bytes.
  $all = [byte[]](@(0..255) + @(0x3F, 0x3F, 0x3D, 0x3F, 0x3F, 0x2F) + @(0))
  Test-That 'the writer succeeds' { (Invoke-Embed 'every' $all) -eq 0 }
  $r = Read-Embedded 'every'
  Test-That 'a last byte of zero is written as a literal' { $r.Form -eq 'literal' }
  Test-That 'the literal holds only \xNN escapes' { $r.WellFormed }
  Test-That 'every byte comes back as the file holds it, the zeros included' { Test-SameBytes $r.Bytes $all }
  $header = Get-Content -LiteralPath (Join-Path $scratch 'every.spv.h') -Raw
  Test-That 'the header says the size and declares the array, aligned, with no byte' {
    $header.Contains("inline constexpr std::size_t k_every_spirv_size = $($all.Length);") -and
    $header.Contains('alignas(4) extern const unsigned char k_every_spirv[k_every_spirv_size];') -and
    $header -notmatch '0x[0-9a-f]{2}|\\x' -and (Get-Item (Join-Path $scratch 'every.spv.h')).Length -le 1024
  }
  Test-That 'the source includes its own header and defines the array with the same alignment and bound' {
    $r.Text.Contains('#include <shaders/every.spv.h>') -and
    $r.Text.Contains('alignas(4) const unsigned char k_every_spirv[k_every_spirv_size] =')
  }

  Write-Host 'the pieces'
  foreach ($size in 1, 2, 3999, 4000, 4001, 4002, 8001) {
    $b = New-Bytes $size 0 $size
    $name = "zero$size"
    Test-That "$size bytes ending in zero: written" { (Invoke-Embed $name $b) -eq 0 }
    $r = Read-Embedded $name
    $want = [Math]::Max(1, [Math]::Ceiling(($size - 1) / 4000))
    Test-That "$size bytes ending in zero: a literal of $want piece(s), each at most 16,380 characters, byte for byte" {
      $r.Form -eq 'literal' -and $r.WellFormed -and $r.Pieces -eq $want -and $r.Longest - 2 -le 16380 -and
      (Test-SameBytes $r.Bytes $b)
    }
  }

  Write-Host 'a last byte that is not zero'
  foreach ($size in 1, 4000, 4001) {
    $b = New-Bytes $size 0x38 (100 + $size)
    $name = "list$size"
    Test-That "$size bytes ending in 0x38: written" { (Invoke-Embed $name $b) -eq 0 }
    $r = Read-Embedded $name
    Test-That "$size bytes ending in 0x38: a list of values, byte for byte" {
      $r.Form -eq 'list' -and $r.WellFormed -and (Test-SameBytes $r.Bytes $b)
    }
  }

  Write-Host 'an empty file'
  Test-That 'an empty file is refused and nothing is written' {
    ((Invoke-Embed 'empty' ([byte[]]@())) -ne 0) -and -not (Test-Path (Join-Path $scratch 'empty.spv.h')) -and
    -not (Test-Path (Join-Path $scratch 'empty.spv.cpp'))
  }

  Write-Host 'an output that already says exactly that is left alone (T183)'
  $b = New-Bytes 5000 0 7
  [void](Invoke-Embed 'same' $b)
  $h = Join-Path $scratch 'same.spv.h'
  $s = Join-Path $scratch 'same.spv.cpp'
  $old = [datetime]'2001-01-01'
  (Get-Item $h).LastWriteTimeUtc = $old
  (Get-Item $s).LastWriteTimeUtc = $old
  [void](Invoke-Embed 'same' $b)
  Test-That 'the same bytes again: neither file is written' {
    (Get-Item $h).LastWriteTimeUtc -eq $old -and (Get-Item $s).LastWriteTimeUtc -eq $old
  }
  $b[10] = [byte](($b[10] + 1) % 256)
  [void](Invoke-Embed 'same' $b)
  Test-That 'one byte changed: the source is written, the header (same size) is not' {
    (Get-Item $h).LastWriteTimeUtc -eq $old -and (Get-Item $s).LastWriteTimeUtc -ne $old -and
    (Test-SameBytes (Read-Embedded 'same').Bytes $b)
  }
  [void](Invoke-Embed 'same' (New-Bytes 5004 0 8))
  Test-That 'the size changed: the header is written' { (Get-Item $h).LastWriteTimeUtc -ne $old }
  Test-That 'no staged file is left behind' { @(Get-ChildItem $scratch -Filter '*.staged').Count -eq 0 }
} finally {
  Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "tools.embed_file: $($failures.Count) of $checks check(s) failed" -ForegroundColor Red
  exit 1
}
Write-Host "tools.embed_file: $checks check(s) passed"
exit 0
