<#
  The licence check (ADR-0014; docs/plan/08-toolchain.md §8.8): the rules tools/license-check.ps1
  applies, kept apart from the tree it reads so tools/license-check.Tests.ps1 can hold them over
  fixtures.

  Three sources say what code the engine takes in, and the check holds them to each other and to
  the policy:

  - third_party/LICENSES.md, the record: one row per dependency, its licence as a short expression
    ("MIT", "Apache-2.0 OR MIT", "MIT OR Unlicense (public domain)") and, in its last column, the
    name its `FetchContent_Declare` gives it (or the directory it is vendored in under third_party/).
  - Every `FetchContent_Declare(<name> ...)` under cmake/ and in any CMakeLists.txt: what a configure
    actually downloads. A declaration with no row is a dependency nobody recorded; a row naming a
    declaration that no longer exists is a record of nothing.
  - The dependency's own licence files, where its sources are on disk (a configured build tree's
    _deps/<name>-src, or a directory vendored under third_party/): the licence the code says it is
    under. A file whose licence the row does not name is a row that is wrong.

  The policy, ADR-0014's: MIT (and MIT-0), BSD, zlib, Apache-2.0, BSL-1.0 and public domain
  (Unlicense, CC0) are allowed; LGPL only as a dynamically linked, user-replaceable library, which
  a row has to say it is; GPL, AGPL, SSPL, the Business Source License and anything proprietary or
  source-available are refused. A row offering alternatives ("A OR B") is allowed when one of them
  is; a row whose licences all apply ("A plus B", "A AND B") needs every one allowed.
#>

Set-StrictMode -Version Latest

$script:Allowed = @('MIT', 'BSD', 'Apache-2.0', 'zlib', 'BSL-1.0', 'public-domain')
$script:Refused = @('GPL', 'AGPL', 'LGPL', 'SSPL', 'BUSL', 'proprietary')

# The licence families an expression names, in the record's vocabulary (SPDX identifiers and the
# words the record uses for them). Order matters only in that AGPL and LGPL are found before GPL.
#
# -File reads a licence file's text instead, by the licences' own wording and titles: a licence
# text mentions others in passing (the Apache-2.0 LLVM exception names the GPLv2 it is compatible
# with), so a file is under GPL when it carries the GPL's title, not when it says "GPL".
function Get-LicenseFamilies {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyString()] [string]$Text, [switch]$File)
  $found = New-Object System.Collections.Generic.List[string]
  $t = $Text
  if ($File) {
    $rules = @(
      @{ Family = 'AGPL'; Pattern = '(?-i)GNU AFFERO GENERAL PUBLIC LICENSE' },
      @{ Family = 'LGPL'; Pattern = '(?-i)GNU (LESSER|LIBRARY) GENERAL PUBLIC LICENSE' },
      @{ Family = 'GPL'; Pattern = '(?-i)GNU GENERAL PUBLIC LICENSE' },
      @{ Family = 'SSPL'; Pattern = '(?-i)Server Side Public License' },
      @{ Family = 'BUSL'; Pattern = '(?-i)Business Source License' },
      @{ Family = 'Apache-2.0'; Pattern = 'Apache License,?\s+Version 2\.0|Apache[- ]2\.0' },
      @{ Family = 'BSL-1.0'; Pattern = 'Boost Software License' },
      @{ Family = 'BSD'; Pattern = 'Redistribution and use in source and binary forms' },
      @{ Family = 'zlib'; Pattern = 'altered source versions must be plainly marked' },
      @{ Family = 'MIT'; Pattern = 'Permission is hereby granted, free of charge|\bMIT License\b|\bMIT No Attribution\b' },
      @{ Family = 'public-domain'; Pattern = 'free and unencumbered software released into the public domain|\bpublic domain\b' }
    )
    foreach ($r in $rules) {
      if ($t -match $r.Pattern -and -not $found.Contains($r.Family)) { $found.Add($r.Family) }
    }
    return $found.ToArray()
  }
  $rules = @(
    @{ Family = 'AGPL'; Pattern = '\bAGPL|Affero' },
    @{ Family = 'LGPL'; Pattern = '\bLGPL|Lesser General Public|Library General Public' },
    @{ Family = 'GPL'; Pattern = '(?<![AL])\bGPL|(?<!Lesser |Library |Affero )General Public License' },
    @{ Family = 'SSPL'; Pattern = '\bSSPL|Server Side Public' },
    @{ Family = 'BUSL'; Pattern = '\bBUSL|Business Source License' },
    @{ Family = 'proprietary'; Pattern = '(?i)\bproprietary\b|source-available|\bcommons clause\b|\ball rights reserved\b' },
    @{ Family = 'Apache-2.0'; Pattern = 'Apache[- ]2(\.0)?|Apache License,? Version 2' },
    @{ Family = 'BSL-1.0'; Pattern = '\bBSL-1\.0\b|Boost Software License' },
    @{ Family = 'BSD'; Pattern = '\bBSD\b|\bBSD-\d-Clause|Redistribution and use in source and binary forms' },
    @{ Family = 'zlib'; Pattern = '(?i)\bzlib\b|altered source versions must be plainly marked' },
    @{ Family = 'MIT'; Pattern = '\bMIT\b|MIT-0|Permission is hereby granted, free of charge' },
    @{ Family = 'public-domain'; Pattern = '(?i)\bpublic domain\b|\bUnlicense\b|\bCC0\b|free and unencumbered software' }
  )
  foreach ($r in $rules) {
    if ($t -match $r.Pattern -and -not $found.Contains($r.Family)) { $found.Add($r.Family) }
  }
  return $found.ToArray()
}

<#
  Whether a row's licence expression is one the policy allows. Returns @{ Ok; Why; Families }.
  `$HowObtained` is the row's "How obtained" cell: LGPL is allowed only where it says the library is
  dynamically linked.
#>
function Test-LicenseExpression {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [AllowEmptyString()] [string]$License, [string]$HowObtained = '')
  $families = @(Get-LicenseFamilies $License)
  if ($families.Count -eq 0) { return @{ Ok = $false; Why = "names no licence the policy knows: '$License'"; Families = $families } }
  $refused = @($families | Where-Object { $_ -in $script:Refused })
  $allowed = @($families | Where-Object { $_ -in $script:Allowed })
  $dynamic = $HowObtained -match '(?i)dynamically linked'
  if ($dynamic) { $refused = @($refused | Where-Object { $_ -ne 'LGPL' }) }
  if ($refused.Count -eq 0) { return @{ Ok = $true; Why = ''; Families = $families } }
  # Alternatives: one allowed choice is enough.
  if ($License -cmatch '\bOR\b' -and $allowed.Count -gt 0) { return @{ Ok = $true; Why = ''; Families = $families } }
  $why = "is under $($refused -join ', '), which ADR-0014 refuses"
  if ('LGPL' -in $refused) { $why += ' (LGPL only as a dynamically linked, user-replaceable library, and the row does not say it is one)' }
  return @{ Ok = $false; Why = $why; Families = $families }
}

# The record's first table: one object per row with Component, Version, License, UsedBy, HowObtained
# and DeclaredAs (the FetchContent names or vendored directories in its last column, backticked).
function Read-LicenseRecord {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  $rows = New-Object System.Collections.Generic.List[object]
  $inTable = $false
  $n = 0
  foreach ($line in (Get-Content -LiteralPath $Path)) {
    $n++
    if (-not $inTable) {
      if ($line -match '^\|\s*Component\s*\|') { $inTable = $true; $header = $line }
      continue
    }
    if ($line -match '^\|\s*-') { continue }
    if ($line -notmatch '^\|') { break }
    $cells = @($line.Trim().Trim('|') -split '\|' | ForEach-Object { $_.Trim() })
    if ($cells.Count -lt 6) { throw "license-check: $Path line ${n}: a row of $($cells.Count) cells where the table has 6 (the last is the name it is declared or vendored as)" }
    $declared = @([regex]::Matches($cells[5], '`([^`]+)`') | ForEach-Object { $_.Groups[1].Value })
    $rows.Add([pscustomobject]@{
      Component = $cells[0]; Version = $cells[1]; License = $cells[2]; UsedBy = $cells[3]
      HowObtained = $cells[4]; DeclaredAs = $declared; Line = $n
    })
  }
  if (-not $inTable) { throw "license-check: $Path has no table whose first column is Component" }
  return $rows.ToArray()
}

# Every `FetchContent_Declare(<name>` under the given files: name, file and line.
function Find-FetchContentDeclarations {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root)
  $files = @()
  $cmakeDir = Join-Path $Root 'cmake'
  if (Test-Path $cmakeDir) { $files += @(Get-ChildItem -LiteralPath $cmakeDir -Recurse -File -Filter '*.cmake') }
  $files += @(Get-ChildItem -LiteralPath $Root -Recurse -File -Filter 'CMakeLists.txt' |
              Where-Object { $_.FullName -notmatch '[\\/](build|_deps|\.git|content|third_party)[\\/]' })
  $out = New-Object System.Collections.Generic.List[object]
  foreach ($f in $files) {
    $n = 0
    foreach ($line in (Get-Content -LiteralPath $f.FullName)) {
      $n++
      if ($line -match '^\s*#') { continue }
      if ($line -match '\bFetchContent_Declare\(\s*([A-Za-z0-9_\-]+)') {
        $rel = [IO.Path]::GetRelativePath($Root, $f.FullName) -replace '\\', '/'
        $out.Add([pscustomobject]@{ Name = $Matches[1]; File = $rel; Line = $n })
      }
    }
  }
  return $out.ToArray()
}

# A dependency's own licence files at the top of its sources: LICENSE*, LICENCE*, COPYING*,
# UNLICENSE*, and <something>_LICENSE* (Luau's lua_LICENSE.txt).
function Get-LicenseFiles([string]$SourceDir) {
  if (-not (Test-Path -LiteralPath $SourceDir)) { return @() }
  return @(Get-ChildItem -LiteralPath $SourceDir -File | Where-Object {
    $_.Name -match '^(?i)(licen[cs]e|copying|unlicense|notice)(\.[a-z]+)?$|^(?i)[a-z0-9]+_licen[cs]e(\.[a-z]+)?$'
  })
}

<#
  The whole check. Returns @{ Problems = [string[]]; Notes = [string[]]; Rows; Declarations }.
  -SourceDirs maps a declared name to where its sources are, when the caller knows (a configured
  build tree's _deps); a name with no entry has its licence files left unread, and a note says so.
#>
function Invoke-LicenseCheck {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root, [hashtable]$SourceDirs = @{})
  $problems = New-Object System.Collections.Generic.List[string]
  $notes = New-Object System.Collections.Generic.List[string]
  $record = Join-Path $Root 'third_party/LICENSES.md'
  $rows = @(Read-LicenseRecord -Path $record)
  $decls = @(Find-FetchContentDeclarations -Root $Root)

  # The record against the policy.
  foreach ($row in $rows) {
    $verdict = Test-LicenseExpression -License $row.License -HowObtained $row.HowObtained
    if (-not $verdict.Ok) { $problems.Add("third_party/LICENSES.md:$($row.Line): $($row.Component) $($verdict.Why)") }
  }

  # What a configure downloads against the record, both ways.
  $byName = @{}
  foreach ($row in $rows) { foreach ($d in $row.DeclaredAs) { $byName[$d.ToLowerInvariant()] = $row } }
  $declared = @{}
  foreach ($d in $decls) {
    $declared[$d.Name.ToLowerInvariant()] = $d
    if (-not $byName.ContainsKey($d.Name.ToLowerInvariant())) {
      $problems.Add("$($d.File):$($d.Line): FetchContent_Declare($($d.Name)) brings code in that third_party/LICENSES.md does not record: add its row, with its licence, before it merges (ADR-0014)")
    }
  }
  # Vendored directories under third_party/ are dependencies too.
  $vendored = @(Get-ChildItem -LiteralPath (Join-Path $Root 'third_party') -Directory -ErrorAction SilentlyContinue)
  foreach ($v in $vendored) {
    $declared[$v.Name.ToLowerInvariant()] = [pscustomobject]@{ Name = $v.Name; File = "third_party/$($v.Name)"; Line = 0 }
    if (-not $byName.ContainsKey($v.Name.ToLowerInvariant())) {
      $problems.Add("third_party/$($v.Name): vendored code that third_party/LICENSES.md does not record")
    }
    if (-not $SourceDirs.ContainsKey($v.Name)) { $SourceDirs[$v.Name] = $v.FullName }
  }
  foreach ($row in $rows) {
    foreach ($name in $row.DeclaredAs) {
      if (-not $declared.ContainsKey($name.ToLowerInvariant())) {
        $problems.Add("third_party/LICENSES.md:$($row.Line): $($row.Component) is recorded as ``$name``, which nothing declares or vendors any more: remove the row or correct the name")
      }
    }
  }

  # The dependency's own licence files against its row.
  $unread = New-Object System.Collections.Generic.List[string]
  foreach ($d in $declared.Values) {
    $row = $byName[$d.Name.ToLowerInvariant()]
    if ($null -eq $row) { continue }
    $dir = $SourceDirs[$d.Name]
    if (-not $dir -or -not (Test-Path -LiteralPath $dir)) { $unread.Add($d.Name); continue }
    $files = @(Get-LicenseFiles $dir)
    if ($files.Count -eq 0) {
      $notes.Add("$($d.Name): no licence file at the top of its sources ($dir); the record says $($row.License)")
      continue
    }
    $named = @(Get-LicenseFamilies $row.License)
    foreach ($f in $files) {
      $found = @(Get-LicenseFamilies -File (Get-Content -LiteralPath $f.FullName -Raw))
      if ($found.Count -eq 0) { $notes.Add("$($d.Name): $($f.Name) names no licence the check recognises"); continue }
      $unrecorded = @($found | Where-Object { $_ -notin $named })
      # A refused licence the row does not offer as an alternative it allows: the code is under it.
      $refused = @($found | Where-Object { $_ -in $script:Refused -and $_ -notin $named })
      if ($refused.Count -gt 0) {
        $problems.Add("$($d.Name): $($f.Name) is under $($refused -join ', '), which ADR-0014 refuses (third_party/LICENSES.md:$($row.Line) says '$($row.License)')")
      } elseif ($unrecorded.Count -gt 0) {
        $problems.Add("$($d.Name): $($f.Name) reads as $($found -join ' and '), and third_party/LICENSES.md:$($row.Line) says '$($row.License)': correct the row, or find out why the code is under a licence the record does not name")
      }
    }
  }
  if ($unread.Count -gt 0) {
    $notes.Add("licence files not read, sources not on disk (configure a preset and pass -BuildDir): $(@($unread | Sort-Object) -join ', ')")
  }
  return @{ Problems = $problems.ToArray(); Notes = $notes.ToArray(); Rows = $rows; Declarations = $decls }
}

<#
  **Ported sources** (roadmap T86): code rewritten from a published work into an engine file, whose
  licence asks that its notice travel with it (fdlibm's). The caller's list (`-Ported`, one entry a
  file: @{ Path = '<repo-relative path>'; Notice = '<a line of the notice>' }) is held against the
  record's "Ported, not vendored" table both ways, and each file must carry its notice line:

  - a port in the list that no row of the table names (a backticked path in its last column);
  - a row naming a path the list does not hold (a record of a port nobody listed);
  - a listed file that is not there, or that does not hold its notice line (the notice dropped).

  Returns the problems as strings, each naming the file and line to fix.
#>
function Test-PortedSources {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root, [object[]]$Ported = @())
  $problems = New-Object System.Collections.Generic.List[string]
  $record = Join-Path $Root 'third_party/LICENSES.md'
  $named = @{}
  $inSection = $false
  $n = 0
  foreach ($line in (Get-Content -LiteralPath $record)) {
    $n++
    if ($line -match '^##\s') { $inSection = $line -match '^##\s+Ported, not vendored\s*$'; continue }
    if (-not $inSection -or $line -notmatch '^\|' -or $line -match '^\|\s*(-|Work\s*\|)') { continue }
    $cells = @($line.Trim().Trim('|') -split '\|' | ForEach-Object { $_.Trim() })
    $paths = @([regex]::Matches($cells[-1], '`([^`]+)`') | ForEach-Object { $_.Groups[1].Value } |
               Where-Object { $_ -match '/' })
    if ($paths.Count -eq 0) { $problems.Add("third_party/LICENSES.md:${n}: a ported work's row names no file it was ported into (a backticked path in its last column)") }
    foreach ($p in $paths) { $named[$p] = $n }
  }
  $listed = @{}
  foreach ($entry in $Ported) {
    $path = [string]$entry.Path
    $listed[$path] = $true
    if (-not $named.ContainsKey($path)) {
      $problems.Add("${path}: listed as a port of a published work, and third_party/LICENSES.md's ""Ported, not vendored"" has no row naming it: add its row, with its licence")
    }
    $file = Join-Path $Root $path
    if (-not (Test-Path -LiteralPath $file)) {
      $problems.Add("${path}: listed as a port, and there is no such file: correct the list in tools/license-check.ps1")
    } elseif (-not (Select-String -LiteralPath $file -SimpleMatch -Pattern ([string]$entry.Notice) -Quiet)) {
      $problems.Add("${path}: a port whose licence asks that its notice be preserved, and the file does not hold it ('$($entry.Notice)')")
    }
  }
  foreach ($p in $named.Keys) {
    if (-not $listed.ContainsKey($p)) {
      $problems.Add("third_party/LICENSES.md:$($named[$p]): records ``$p`` as a port, which tools/license-check.ps1's list of ported sources does not hold: add it to the list or remove the row")
    }
  }
  return $problems.ToArray()
}

<#
  **Routines that follow a source** (roadmap T456): a routine or two of an engine source written
  after published code, credited in the record's section of that name. Two things say so, and the
  check holds them to each other:

  - The credit tag, a comment line of its own above the routine: `// engine-credit: <work>`. A
    machine can find nothing else in a comment: "follows the code of" and "the credit is at" are
    prose, and a comment that cites a paper owes nothing here.
  - The section's table, a row a work. A row's name is its Work cell up to the first comma or
    bracket, without quotation marks, and the tag gives exactly that name. In the last cell a
    backticked word with a slash is a file; one without is a routine of the file before it.

  Beneath the table, "### The notices" keeps the licence texts in fenced blocks. A work's notice is
  the block whose lead-in names it in bold (**work**), or, in a block several works share, the lines
  under `work:` up to a blank line, with the licence's text once in the block.

  A row whose licence cell says **... to be rewritten (R7)**, in bold, is a routine the tree still has
  and should not: its source grants nothing that covers it. The row and the tags are held as any
  other's, so the routine cannot be lost sight of; its licence and notice are not judged, because
  there is no grant to judge, and the summary names it on every run until the routine is gone. The id
  is the roadmap row that rewrites it, and Test-RewriteMarks holds the mark to that row.
#>
$script:CreditSection = 'Routines that follow a source'
$script:CreditRoots = @('core', 'foundation', 'domain', 'systems', 'apps', 'game', 'tools', 'tests', 'templates')
$script:CreditExtensions = @('.h', '.hh', '.hpp', '.hxx', '.ipp', '.inl', '.inc', '.c', '.cc', '.cpp', '.cxx',
                             '.slang', '.hlsl', '.glsl', '.js', '.mjs', '.ts', '.css', '.html', '.luau', '.schema')
$script:CreditSkippedDirs = @('third_party', 'build', '_deps', 'node_modules', '.git')

# The section's rows (Name, License, Files, Line, ToBeRewritten and the RewriteRow its mark names; a
# file is its Path and the Routines the row names in it) and its notices (Lead, Lines, Line). A page
# without the section has neither. A page it cannot read as this shape is an error, never a page with
# nothing on it.
function Read-CreditRecord {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  # A module does not inherit its caller's preference, and a failed read must not become a pass.
  $ErrorActionPreference = 'Stop'
  $rows = New-Object System.Collections.Generic.List[object]
  $notices = New-Object System.Collections.Generic.List[object]
  $lines = [IO.File]::ReadAllLines($Path)
  $inSection = $false
  $inNotices = $false
  $inTable = $false
  $sectionLine = 0
  $tables = 0
  $fence = $null
  $fenceLine = 0
  $lead = ''
  for ($i = 0; $i -lt $lines.Count; $i++) {
    $line = $lines[$i]
    $n = $i + 1
    if ($null -ne $fence) {
      if ($line -match '^```') {
        if ($inNotices) { $notices.Add([pscustomobject]@{ Lead = $lead; Lines = $fence.ToArray(); Line = $fenceLine }) }
        $fence = $null
        $lead = ''
      } else { $fence.Add($line) }
      continue
    }
    if ($line -match '^```') {
      $fence = New-Object System.Collections.Generic.List[string]
      $fenceLine = $n
      continue
    }
    if ($line -match '^##\s') {
      $inSection = $line -match "^##\s+$([regex]::Escape($script:CreditSection))\s*$"
      $inNotices = $false
      $inTable = $false
      if ($inSection) {
        if ($sectionLine -gt 0) { throw "license-check: $Path line ${n}: a second ""$($script:CreditSection)"" (the first is at line $sectionLine)" }
        $sectionLine = $n
      }
      continue
    }
    if (-not $inSection) { continue }
    if ($line -match '^###\s') {
      $inNotices = $line -match '^###\s+The notices\s*$'
      $inTable = $false
      $lead = ''
      continue
    }
    if ($inNotices) { $lead += "$line`n"; continue }
    if ($line -notmatch '^\|') { $inTable = $false; continue }
    if (-not $inTable) {
      if ($line -notmatch '^\|\s*Work\s*\|') { throw "license-check: $Path line ${n}: a table under ""$($script:CreditSection)"" whose first column is not Work" }
      $inTable = $true
      $tables++
      continue
    }
    if ($line -match '^\|\s*-') { continue }
    $cells = @($line.Trim().Trim('|') -split '\|' | ForEach-Object { $_.Trim() })
    if ($cells.Count -ne 5) { throw "license-check: $Path line ${n}: a row of $($cells.Count) cells where the table has 5 (work, version, license, what follows it, where)" }
    $name = ($cells[0] -replace '\s*[,(].*$', '').Trim('"', '`', ' ')
    if (-not $name) { throw "license-check: $Path line ${n}: a row whose first cell names no work before its first comma or bracket" }
    $files = New-Object System.Collections.Generic.List[object]
    foreach ($m in [regex]::Matches($cells[4], '`([^`]+)`')) {
      $word = $m.Groups[1].Value
      if ($word.Contains('/')) {
        $files.Add([pscustomobject]@{ Path = $word; Routines = (New-Object System.Collections.Generic.List[string]) })
      } elseif ($files.Count -gt 0) {
        $files[$files.Count - 1].Routines.Add($word)
      } else {
        throw "license-check: $Path line ${n}: the row names ``$word`` before any file it could be in (a backticked path comes first, its routines after it)"
      }
    }
    $mark = [regex]::Match($cells[2], '\*\*[^*]*\bto be rewritten(?: \(([A-Z]\d+)\))?\*\*')
    $rows.Add([pscustomobject]@{
      Name = $name; License = $cells[2]; Files = $files.ToArray(); Line = $n
      ToBeRewritten = $mark.Success; RewriteRow = $mark.Groups[1].Value
    })
  }
  if ($null -ne $fence) { throw "license-check: $Path line ${fenceLine}: a fenced block that nothing closes" }
  if ($sectionLine -gt 0 -and $tables -eq 0) { throw "license-check: $Path line ${sectionLine}: ""$($script:CreditSection)"" has no table whose first column is Work" }
  return @{ Rows = $rows.ToArray(); Notices = $notices.ToArray() }
}

# Every credit tag and every rewrite mark in the engine's own sources, in one reading of them:
# @{ Credits; Rewrites }. Each has its File, its Line, the Routine line under the comment, that line's
# number (At, so a tag and a mark over one routine can be told) and Code, the routine's declaration. A
# credit has the Name of its work; a mark, `// engine-rewrite: <row> <reason>`, its Row and its
# Reason. The Name, or the Row, is empty when the line is not written as it must be: each has one form,
# and whatever comes near it is reported rather than passed over: the words in a sentence, a string, a
# block comment, after code or beside another marker, or misspelt.
function Find-SourceTags {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root)
  $ErrorActionPreference = 'Stop'
  $paths = New-Object System.Collections.Generic.List[string]
  $pending = New-Object System.Collections.Generic.Stack[string]
  foreach ($top in $script:CreditRoots) {
    $dir = Join-Path $Root $top
    if (Test-Path -LiteralPath $dir) { $pending.Push((Resolve-Path -LiteralPath $dir).ProviderPath) }
  }
  while ($pending.Count -gt 0) {
    $current = $pending.Pop()
    foreach ($sub in [IO.Directory]::EnumerateDirectories($current)) {
      if ($script:CreditSkippedDirs -notcontains [IO.Path]::GetFileName($sub)) { $pending.Push($sub) }
    }
    foreach ($file in [IO.Directory]::EnumerateFiles($current)) {
      if ($script:CreditExtensions -contains [IO.Path]::GetExtension($file)) { $paths.Add($file) }
    }
  }
  $near = '(?i)\bengine[-_]?(credit|rewrite)'
  $marker = '(?i)\bengine[-_]?(lint|credit|rewrite)'
  $paths.Sort([StringComparer]::Ordinal)
  $base = (Resolve-Path -LiteralPath $Root).ProviderPath
  $credits = New-Object System.Collections.Generic.List[object]
  $rewrites = New-Object System.Collections.Generic.List[object]
  foreach ($file in $paths) {
    if ([IO.File]::ReadAllText($file) -notmatch $near) { continue }
    $rel = [IO.Path]::GetRelativePath($base, $file) -replace '\\', '/'
    $lines = [IO.File]::ReadAllLines($file)
    for ($i = 0; $i -lt $lines.Count; $i++) {
      if ($lines[$i] -notmatch $near) { continue }
      $isRewrite = $Matches[1] -eq 'rewrite'
      $name = if ($lines[$i] -cmatch '^\s*// engine-credit: (\S.*?)\s*$') { $Matches[1] } else { '' }
      if ($name -match $marker) { $name = '' }
      $row, $reason = if ($lines[$i] -cmatch '^\s*// engine-rewrite: ([A-Z]\d+) (\S.*?)\s*$') { $Matches[1], $Matches[2] } else { '', '' }
      if ($reason -match $marker) { $row = '' }
      # The routine: the first line of code under the comment, and its declaration up to its body.
      $j = $i + 1
      while ($j -lt $lines.Count -and $lines[$j] -match '^\s*($|//|/?\*|\[.*\]\s*$|template\b.*>\s*$)') { $j++ }
      $routine = if ($j -lt $lines.Count) { $lines[$j].Trim() } else { '' }
      $code = ''
      for ($k = $j; $k -lt $lines.Count -and $k -lt $j + 8; $k++) {
        $code += $lines[$k] + "`n"
        if ($lines[$k] -match '[{;]') { break }
      }
      # The declaration alone: a one-line body, or a comment after it, may name another routine.
      $code = ($code -replace '//[^\n]*', '') -replace '(?s)[{;].*$', ''
      if ($isRewrite) {
        $rewrites.Add([pscustomobject]@{ Row = $row; Reason = $reason; File = $rel; Line = $i + 1; Routine = $routine; At = $j + 1; Code = $code })
      } else {
        $credits.Add([pscustomobject]@{ Name = $name; File = $rel; Line = $i + 1; Routine = $routine; At = $j + 1; Code = $code })
      }
    }
  }
  return @{ Credits = $credits.ToArray(); Rewrites = $rewrites.ToArray() }
}

# Whether a text holds a name as a whole word.
function Test-HoldsWord([string]$Text, [string]$Word) {
  return [regex]::IsMatch($Text, "(?<!\w)$([regex]::Escape($Word))(?!\w)")
}

# What is wrong with a row's notice, or '' when it is there: the work's own part of a block, a
# copyright line in it where the row gives one, and the text of a licence the row names.
function Test-CreditNotice([object]$Row, [object[]]$Notices) {
  foreach ($notice in $Notices) {
    $part = $null
    if ($notice.Lead.Contains("**$($Row.Name)**")) {
      $part = @($notice.Lines)
    } else {
      $at = [Array]::IndexOf([string[]]$notice.Lines, "$($Row.Name):")
      if ($at -lt 0) { continue }
      $part = @()
      for ($i = $at + 1; $i -lt $notice.Lines.Count -and $notice.Lines[$i].Trim(); $i++) { $part += $notice.Lines[$i] }
    }
    $where = "the notice at line $($notice.Line)"
    if (-not (($part -join '').Trim())) { return "$where names the work and says nothing under it" }
    # Each line the row gives, by its years and its holder's first word: a source may have several.
    $line = 'Copyright (?:\([cC]\) )?(\d{4}(?:-\d{4})? \w+)'
    $kept = @([regex]::Matches(($part -join "`n"), $line) | ForEach-Object { $_.Groups[1].Value })
    $lost = @([regex]::Matches($Row.License, $line) | ForEach-Object { $_.Groups[1].Value } | Where-Object { $kept -cnotcontains $_ })
    if ($lost.Count -gt 0) { return "$where holds no copyright line of $($lost -join ', of '), and the row gives one" }
    $text = ($notice.Lines -join ' ') -replace '\s+', ' '
    $named = @(Get-LicenseFamilies $Row.License)
    if (@(Get-LicenseFamilies -File $text | Where-Object { $_ -in $named }).Count -eq 0) {
      return "$where does not hold the text of $($named -join ' or ')"
    }
    return ''
  }
  return '"The notices" holds none for it'
}

<#
  The section against the tree, both ways. `-PageOnly` lists the files a row credits that carry no
  tag because they may not be edited (frozen references). Returns @{ Problems; Rows; Credits;
  Rewrites }, the last the rewrite marks as they were read, for Test-RewriteMarks to judge.

  It judges a licence only as the record states it, by the rules the dependencies are held to. It
  opens no source, and it cannot see a routine that follows one and carries no tag.
#>
function Test-FollowedSources {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root, [string[]]$PageOnly = @())
  $ErrorActionPreference = 'Stop'
  $problems = New-Object System.Collections.Generic.List[string]
  $page = 'third_party/LICENSES.md'
  $record = Read-CreditRecord -Path (Join-Path $Root $page)
  $rows = @($record.Rows)
  $tagged = Find-SourceTags -Root $Root
  $credits = @($tagged.Credits)

  # A name is one work's: the tags could not say which of two rows they mean.
  foreach ($twice in @($rows | Group-Object -Property Name | Where-Object { $_.Count -gt 1 })) {
    $problems.Add("${page}:$($twice.Group[1].Line): a second row named ``$($twice.Group[1].Name)`` (the first is at line $($twice.Group[0].Line), as ``$($twice.Group[0].Name)``): make them one row, or give each work a name of its own")
  }

  # A tag with no entry.
  foreach ($credit in $credits) {
    $at = "$($credit.File):$($credit.Line)"
    $over = if ($credit.Routine) { " above ``$($credit.Routine)``" } else { '' }
    if (-not $credit.Name) {
      $problems.Add("${at}: an engine-credit tag$over that is not written as one: a comment line of its own, ``// engine-credit: <work>``")
      continue
    }
    if (-not $credit.Routine) {
      $problems.Add("${at}: the tag credits ``$($credit.Name)`` and no code follows it: put it above the routine, or remove it")
      continue
    }
    $named = @($rows | Where-Object { $_.Name -ceq $credit.Name })
    if ($named.Count -eq 0) {
      $problems.Add("${at}: the tag$over credits ``$($credit.Name)``, and ""$($script:CreditSection)"" in $page has no row of that name: add the row, with its licence, and the notice the licence asks to be kept")
      continue
    }
    $entries = @($named | ForEach-Object { $_.Files } | Where-Object { $_.Path -ceq $credit.File })
    if ($entries.Count -eq 0) {
      $problems.Add("${at}: the tag$over credits ``$($credit.Name)``, and its row (${page}:$($named[0].Line)) does not name this file: add the file and the routine to the row")
      continue
    }
    # A row that names routines in the file names all of them; one that names the file alone covers it.
    if (@($entries | Where-Object { $_.Routines.Count -eq 0 }).Count -gt 0) { continue }
    $listed = @($entries | ForEach-Object { $_.Routines })
    if (@($listed | Where-Object { Test-HoldsWord $credit.Code $_ }).Count -eq 0) {
      $problems.Add("${at}: the tag$over credits ``$($credit.Name)``, and its row (${page}:$($named[0].Line)) names only $($listed -join ', ') in this file: add the routine to the row")
    }
  }

  # An entry the tree no longer answers, a licence the policy refuses, a notice that is missing.
  foreach ($row in $rows) {
    $at = "${page}:$($row.Line)"
    if (@($row.Files).Count -eq 0) { $problems.Add("${at}: $($row.Name) names no file that follows it (a backticked path in its last column)") }
    foreach ($entry in $row.Files) {
      $file = Join-Path $Root $entry.Path
      if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        $problems.Add("${at}: $($row.Name) is credited in ``$($entry.Path)``, and there is no such file: correct the path or remove it")
        continue
      }
      # Code alone: a comment may still name a routine that is gone.
      $code = [IO.File]::ReadAllText($file) -replace '//[^\n]*', '' -replace '(?s)/\*.*?\*/', ''
      $tags = @($credits | Where-Object { $_.Name -ceq $row.Name -and $_.File -ceq $entry.Path })
      foreach ($routine in $entry.Routines) {
        if (-not (Test-HoldsWord $code $routine)) {
          $problems.Add("${at}: $($row.Name) is credited for ``$routine`` in ``$($entry.Path)``, whose code has no such name: correct the routine or remove it")
        } elseif ($tags.Count -gt 0 -and @($tags | Where-Object { Test-HoldsWord $_.Code $routine }).Count -eq 0) {
          $problems.Add("${at}: $($row.Name) is credited for ``$routine`` in ``$($entry.Path)``, and none of the file's ``engine-credit: $($row.Name)`` tags stands over it: tag it too, or remove the routine from the row")
        }
      }
      if ($tags.Count -eq 0 -and $PageOnly -cnotcontains $entry.Path) {
        $problems.Add("${at}: $($row.Name) is credited in ``$($entry.Path)``, and no comment there carries ``engine-credit: $($row.Name)``: tag the routine, or remove the file from the row if it follows the work no longer")
      }
    }
    # Nothing is granted for these, so there is no licence to judge; Get-FollowedSummary names them.
    if ($row.ToBeRewritten) { continue }
    $verdict = Test-LicenseExpression -License $row.License
    if (-not $verdict.Ok) { $problems.Add("${at}: $($row.Name) $($verdict.Why)"); continue }
    # Public domain asks for no notice; every other licence on ADR-0014's list does.
    $free = 'public-domain' -in $verdict.Families -and ($row.License -cmatch '\bOR\b' -or @($verdict.Families).Count -eq 1)
    if ($free) { continue }
    $fault = Test-CreditNotice -Row $row -Notices $record.Notices
    if ($fault) {
      $problems.Add("${at}: $($row.Name) is under $($verdict.Families -join ', '), which asks that its notice be kept, and $fault (routines in $(@($row.Files | ForEach-Object { $_.Path }) -join ', '))")
    }
  }

  # The list of files credited on the page alone only shrinks.
  foreach ($path in $PageOnly) {
    if (@($rows | ForEach-Object { $_.Files } | Where-Object { $_.Path -ceq $path }).Count -eq 0) {
      $problems.Add("${path}: listed in tools/license-check.ps1 as credited on the page alone, and no row of ""$($script:CreditSection)"" names it: remove it from the list")
    } elseif (@($credits | Where-Object { $_.File -ceq $path }).Count -gt 0) {
      $problems.Add("${path}: listed in tools/license-check.ps1 as credited on the page alone, and it carries a tag: remove it from the list")
    }
  }
  return @{ Problems = $problems.ToArray(); Rows = $rows; Credits = $credits; Rewrites = @($tagged.Rewrites) }
}

# What a clean result says of the section, with every work that is to be rewritten by name.
function Get-FollowedSummary {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [hashtable]$Followed)
  $owed = @($Followed.Rows | Where-Object { $_.ToBeRewritten })
  $text = "$(@($Followed.Credits).Count) credits to $(@($Followed.Rows).Count) followed works, each recorded with the notice its licence asks for"
  if ($owed.Count -eq 0) { return $text }
  $names = @($owed | ForEach-Object { "$($_.Name) ($(@($_.Files | ForEach-Object { $_.Path }) -join ', '))" })
  return "$text, except $($owed.Count) TO BE REWRITTEN, recorded and its licence not judged: $($names -join '; ')"
}

<#
  **Routines that are to be rewritten** (roadmap T456). A routine the tree has no right to keep, or
  whose right to it nobody could establish, stands until it is rewritten, and what ends that is work
  and not a date. So three things name the roadmap row that rewrites it, and the check holds them to
  each other and to docs/roadmap.md:

  - The mark, a comment line of its own above the routine: `// engine-rewrite: R7 <reason>`.
  - A line of tools/rewrite-exemptions.txt: `<file> <routine>: R7 <reason>`.
  - Where the routine carries a credit tag, the mark in its work's licence cell, by the same id.

  A mark stands while its row is open, in progress or blocked. With the row done the routine should
  have gone with it, with no row nobody is going to rewrite it, and a deferred row would let it stay
  without an end, which is the owner's to grant: all three are refused, and so is a state the roadmap
  does not define.
#>
$script:RewriteList = 'tools/rewrite-exemptions.txt'
$script:Roadmap = 'docs/roadmap.md'
$script:OwedStates = @('open', 'in progress', 'blocked')

# The state of every item of the roadmap, by id: the word its State cell starts with, or the start of
# the cell as it stands when that is no word the page defines. An item table is one whose header row's
# first cell is '#' (tools/docs-check.ps1 holds the page to that shape); an id in any other table is
# no item.
function Read-RoadmapStates {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Path)
  $ErrorActionPreference = 'Stop'
  $states = @{}
  if (-not (Test-Path -LiteralPath $Path)) { return $states }
  $column = -1
  $inTable = $false
  $fenced = $false
  foreach ($line in [IO.File]::ReadAllLines($Path)) {
    if ($line -match '^\s*```') { $fenced = -not $fenced }
    if ($fenced -or $line -notmatch '^\s*\|') { $inTable = $false; continue }
    $cells = @((($line.Trim() -replace '\\\|', '/') -replace '^\|', '' -replace '\|$', '') -split '\|' | ForEach-Object { $_.Trim() })
    if (-not $inTable) {
      $inTable = $true
      $column = if ($cells[0] -eq '#') { [Array]::IndexOf([string[]]$cells, 'State') } else { -1 }
      continue
    }
    if ($column -lt 0 -or $column -ge $cells.Count -or $cells[0] -cnotmatch '^[A-Z]\d+$' -or $states.ContainsKey($cells[0])) { continue }
    $cell = $cells[$column]
    $states[$cells[0]] = if ($cell -cmatch '^(done|in progress|open|blocked|deferred)\b') { $Matches[1] } else { $cell.Substring(0, [Math]::Min(40, $cell.Length)) }
  }
  return $states
}

# Whether a mark stands over the routine a line of the list names. A declaration is read up to its
# first parenthesis, because a parameter may have another routine's name and is not that routine. One
# with no parenthesis (a type, a constant) is read whole, its initializer included.
function Test-MarkIsOver([object]$Mark, [string]$Routine) {
  return Test-HoldsWord ($Mark.Code -replace '(?s)\(.*$', '') $Routine
}

<#
  The marks, the list and the record against each other and the roadmap. `-Followed` is
  Test-FollowedSources' result. Returns the problems as strings, each naming the file and line to fix.
#>
function Test-RewriteMarks {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [string]$Root, [Parameter(Mandatory)] [hashtable]$Followed)
  $ErrorActionPreference = 'Stop'
  $problems = New-Object System.Collections.Generic.List[string]
  $marks = @($Followed.Rewrites)
  $states = Read-RoadmapStates -Path (Join-Path $Root $script:Roadmap)

  # The list, read as the other exemption lists are: a line says what it excuses and why.
  $entries = New-Object System.Collections.Generic.List[object]
  $listPath = Join-Path $Root $script:RewriteList
  if (Test-Path -LiteralPath $listPath) {
    $n = 0
    foreach ($line in [IO.File]::ReadAllLines($listPath)) {
      $n++
      if ($line -match '^\s*(#|$)') { continue }
      if ($line -cnotmatch '^\s*([^:\s]+)\s+([^:\s]+)\s*:\s*([A-Z]\d+)\s+(\S.*)$') {
        $problems.Add("$($script:RewriteList):${n}: a line is ""<file> <routine>: <roadmap row> <reason>"", and the reason says why the routine cannot stay as it is: $($line.Trim())")
        continue
      }
      $entry = [pscustomobject]@{ File = $Matches[1]; Routine = $Matches[2]; Row = $Matches[3]; Line = $n }
      $first = @($entries | Where-Object { $_.File -ceq $entry.File -and $_.Routine -ceq $entry.Routine })
      if ($first.Count -gt 0) {
        $problems.Add("$($script:RewriteList):${n}: ``$($entry.Routine)`` in $($entry.File) is listed twice (the first is at line $($first[0].Line)): remove one")
        continue
      }
      $entries.Add($entry)
    }
  }

  foreach ($mark in $marks) {
    $at = "$($mark.File):$($mark.Line)"
    $over = if ($mark.Routine) { " above ``$($mark.Routine)``" } else { '' }
    if (-not $mark.Row) {
      $problems.Add("${at}: an engine-rewrite mark$over that is not written as one: a comment line of its own, ``// engine-rewrite: <roadmap row> <reason>``")
      continue
    }
    if (-not $mark.Routine) {
      $problems.Add("${at}: the mark names $($mark.Row) and no code follows it: put it above the routine, or remove it")
      continue
    }
    if (-not $states.ContainsKey($mark.Row)) {
      $problems.Add("${at}: the mark$over names $($mark.Row), and $($script:Roadmap) has no such row: nobody is going to rewrite the routine, so name the row that will")
    } elseif ($states[$mark.Row] -ceq 'done') {
      $problems.Add("${at}: the mark$over names $($mark.Row), which is done, and the routine is still marked: replace it and remove its mark and its line of $($script:RewriteList), or say on the row what is still owed")
    } elseif ($states[$mark.Row] -ceq 'deferred') {
      $problems.Add("${at}: the mark$over names $($mark.Row), which is deferred: that is a stay with no end for a routine the tree should not have, and such a stay is the owner's to grant, so take the row up or name one that is open, in progress or blocked")
    } elseif ($script:OwedStates -cnotcontains $states[$mark.Row]) {
      $problems.Add("${at}: the mark$over names $($mark.Row), whose state in $($script:Roadmap) is none the page defines: ""$($states[$mark.Row])""")
    }
    $listed = @($entries | Where-Object { $_.File -ceq $mark.File -and (Test-MarkIsOver $mark $_.Routine) })
    if ($listed.Count -eq 0) {
      $problems.Add("${at}: the mark$over has no line in $($script:RewriteList): add ""$($mark.File) <routine>: $($mark.Row) <reason>""")
    } elseif ($listed[0].Row -cne $mark.Row) {
      $problems.Add("${at}: the mark$over names $($mark.Row), and its line ($($script:RewriteList):$($listed[0].Line)) names $($listed[0].Row): one row rewrites it")
    }
  }

  # A line nothing answers any more: the list only shrinks.
  foreach ($entry in $entries) {
    $here = @($marks | Where-Object { $_.Row -and $_.File -ceq $entry.File -and (Test-MarkIsOver $_ $entry.Routine) })
    if ($here.Count -gt 0) { continue }
    $why = if (Test-Path -LiteralPath (Join-Path $Root $entry.File) -PathType Leaf) { "no ``engine-rewrite`` mark stands over ``$($entry.Routine)`` in $($entry.File)" } else { "there is no file $($entry.File)" }
    $problems.Add("$($script:RewriteList):$($entry.Line): $why, so the line is no longer needed: remove it in the change that rewrites the routine")
  }

  # The record's mark excuses a work's licence, so it covers marked routines alone, and by the same row.
  foreach ($row in @($Followed.Rows | Where-Object { $_.ToBeRewritten })) {
    $at = "third_party/LICENSES.md:$($row.Line)"
    if (-not $row.RewriteRow) {
      $problems.Add("${at}: $($row.Name) is marked to be rewritten and the mark names no roadmap row: write **... to be rewritten (<row>)**")
      continue
    }
    foreach ($credit in @($Followed.Credits | Where-Object { $_.Name -ceq $row.Name -and $_.Routine })) {
      if (@($marks | Where-Object { $_.File -ceq $credit.File -and $_.At -eq $credit.At -and $_.Row -ceq $row.RewriteRow }).Count -eq 0) {
        $problems.Add("$($credit.File):$($credit.Line): ``$($credit.Routine)`` follows $($row.Name), which $at marks to be rewritten by $($row.RewriteRow), and no ``engine-rewrite: $($row.RewriteRow)`` mark stands over it")
      }
    }
  }
  return $problems.ToArray()
}

# The count of marked routines, whole and by row, for the last line of a clean run. A routine marked
# twice is one routine.
function Get-RewriteSummary {
  [CmdletBinding()]
  param([Parameter(Mandatory)] [hashtable]$Followed)
  $marks = @($Followed.Rewrites | Sort-Object -Property File, At -Unique)
  if ($marks.Count -eq 0) { return '0 routines marked to be rewritten' }
  $each = @($marks | Group-Object -Property Row | Sort-Object -Property Name | ForEach-Object { "$($_.Count) by $($_.Name)" })
  return "$($marks.Count) routine$(if ($marks.Count -ne 1) { 's' }) marked to be rewritten ($($each -join ', '))"
}

Export-ModuleMember -Function Get-LicenseFamilies, Test-LicenseExpression, Read-LicenseRecord,
  Find-FetchContentDeclarations, Get-LicenseFiles, Invoke-LicenseCheck, Test-PortedSources,
  Read-CreditRecord, Find-SourceTags, Test-FollowedSources, Get-FollowedSummary, Read-RoadmapStates,
  Test-RewriteMarks, Get-RewriteSummary
