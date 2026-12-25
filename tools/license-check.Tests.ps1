#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for the licence check (tools/lib/LicenseCheck.psm1, tools/license-check.ps1). Runs under
  CTest as `tools.license_check`.

.DESCRIPTION
  The check is what keeps ADR-0014's promise, so its rules are held over fixture trees written
  here: the policy over licence expressions (alternatives, conjunctions, LGPL's one exception),
  a declaration nobody recorded, a record of nothing, vendored code, and a licence file that
  disagrees with its row — and that a licence text which only mentions the GPL in passing (the
  Apache-2.0 LLVM exception does) is not read as the GPL. The ported sources (T86) and the routines
  that follow a source (T456) are held the same way, a case for each refusal. Then the script runs
  over this tree.

      pwsh tools/license-check.Tests.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Import-Module (Join-Path $PSScriptRoot 'lib/LicenseCheck.psm1') -Force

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
function Ok([string]$license, [string]$how = '') { (Test-LicenseExpression -License $license -HowObtained $how).Ok }

Write-Host 'the policy over a row''s licence'
Test-That 'each licence ADR-0014 names is allowed' {
  (Ok 'MIT') -and (Ok 'BSD-3-Clause') -and (Ok 'zlib') -and (Ok 'Apache-2.0') -and (Ok 'BSL-1.0') -and (Ok 'public domain') -and
  (Ok 'Unlicense') -and (Ok 'Apache-2.0 WITH LLVM-exception') -and (Ok 'Unlicense (public domain) OR MIT-0')
}
Test-That 'GPL, AGPL, SSPL, BUSL and proprietary are refused' {
  -not (Ok 'GPL-3.0') -and -not (Ok 'GPL-2.0-or-later') -and -not (Ok 'AGPL-3.0') -and -not (Ok 'SSPL-1.0') -and
  -not (Ok 'BUSL-1.1') -and -not (Ok 'proprietary') -and -not (Ok 'source-available')
}
Test-That 'one allowed alternative is enough' { (Ok 'MIT OR GPL-3.0') -and (Ok 'GPL-2.0 OR Apache-2.0') }
Test-That 'licences that all apply need every one allowed' { (Ok 'MIT plus BSD-3-Clause') -and -not (Ok 'MIT plus GPL-2.0') -and -not (Ok 'MIT AND LGPL-2.1') }
Test-That 'LGPL only where the row says it is dynamically linked' {
  -not (Ok 'LGPL-2.1') -and (Ok 'LGPL-2.1' 'a shared library, dynamically linked and user-replaceable')
}
Test-That 'an expression naming no licence is refused rather than passed' { -not (Ok 'see the website') }
Test-That 'AGPL and LGPL are not read as GPL' {
  ((Get-LicenseFamilies 'AGPL-3.0') -join ',') -eq 'AGPL' -and ((Get-LicenseFamilies 'LGPL-2.1') -join ',') -eq 'LGPL'
}

Write-Host 'a licence file''s text'
$llvm = "Apache License, Version 2.0`n---- LLVM Exceptions to the Apache 2.0 License ----`nIn addition, if you combine or link compiled forms of this Software with software that is licensed under the GPLv2 (""Combined Software"") ..."
Test-That 'the LLVM exception''s mention of the GPLv2 is not the GPL' { ((Get-LicenseFamilies -File $llvm) -join ',') -eq 'Apache-2.0' }
Test-That 'the GPL''s own title is' { (Get-LicenseFamilies -File "GNU GENERAL PUBLIC LICENSE`nVersion 3, 29 June 2007") -contains 'GPL' }
Test-That 'MIT, zlib, BSD and the Unlicense by their wording' {
  ((Get-LicenseFamilies -File 'Permission is hereby granted, free of charge, to any person') -join ',') -eq 'MIT' -and
  ((Get-LicenseFamilies -File '2. Altered source versions must be plainly marked as such') -join ',') -eq 'zlib' -and
  ((Get-LicenseFamilies -File 'Redistribution and use in source and binary forms, with or without') -join ',') -eq 'BSD' -and
  ((Get-LicenseFamilies -File 'This is free and unencumbered software released into the public domain.') -join ',') -eq 'public-domain'
}

Write-Host 'a tree'
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-license-check-" + [guid]::NewGuid().ToString('N'))
function New-Tree([string[]]$rows, [string[]]$declares, [hashtable]$licenseFiles = @{}) {
  $t = Join-Path $scratch ([guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Force -Path (Join-Path $t 'third_party'), (Join-Path $t 'cmake') | Out-Null
  $md = @('# Third-party components', '', '| Component | Version | License | Used by | How obtained | Declared as |', '|---|---|---|---|---|---|') + $rows +
        @('', '## Consulted, not vendored', '', '| Work | License | What was taken | Where it is used |', '|---|---|---|---|', '| A paper | GPL-3.0 | an idea | nowhere |')
  $md -join "`n" | Set-Content (Join-Path $t 'third_party/LICENSES.md')
  ($declares | ForEach-Object { "FetchContent_Declare($_`n  GIT_REPOSITORY https://example.invalid/$_.git)" }) -join "`n" | Set-Content (Join-Path $t 'cmake/Deps.cmake')
  '# FetchContent_Declare(commented_out' | Set-Content (Join-Path $t 'CMakeLists.txt')
  $dirs = @{}
  foreach ($name in $licenseFiles.Keys) {
    $src = Join-Path $t "_deps/$name-src"
    New-Item -ItemType Directory -Force -Path $src | Out-Null
    $licenseFiles[$name] | Set-Content (Join-Path $src 'LICENSE')
    $dirs[$name] = $src
  }
  return @{ Root = $t; Sources = $dirs }
}
function Row([string]$name, [string]$license, [string]$declared = $name) { "| $name | 1.0 | $license | domain/x | FetchContent | ``$declared`` |" }
$mit = 'MIT License. Permission is hereby granted, free of charge, to any person obtaining a copy'
try {
  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'beta' 'zlib')) @('alpha', 'beta') @{ alpha = $mit; beta = 'Altered source versions must be plainly marked as such.' }
  $r = Invoke-LicenseCheck -Root $t.Root -SourceDirs $t.Sources
  Test-That 'a recorded, allowed, agreeing tree is clean, and a commented-out declaration is not one' { $r.Problems.Count -eq 0 -and @($r.Declarations).Count -eq 2 }
  Test-That 'the consulted works'' table is not the record' { @($r.Rows).Count -eq 2 }

  $t = New-Tree @((Row 'alpha' 'MIT')) @('alpha', 'gamma')
  $r = Invoke-LicenseCheck -Root $t.Root
  Test-That 'a declaration nobody recorded fails, naming it and where it is declared' {
    $r.Problems.Count -eq 1 -and $r.Problems[0] -match '^cmake/Deps\.cmake:\d+: FetchContent_Declare\(gamma\)'
  }
  Test-That 'licence files it could not read are a note, not a pass in silence' { @($r.Notes | Where-Object { $_ -match 'not read.*alpha' }).Count -eq 1 }

  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'old' 'MIT')) @('alpha')
  $r = Invoke-LicenseCheck -Root $t.Root
  Test-That 'a row naming a declaration that no longer exists fails' { $r.Problems.Count -eq 1 -and $r.Problems[0] -match 'old is recorded as `old`, which nothing declares' }

  $t = New-Tree @((Row 'alpha' 'GPL-3.0')) @('alpha')
  $r = Invoke-LicenseCheck -Root $t.Root
  Test-That 'a recorded licence the policy refuses fails, naming the dependency' { $r.Problems.Count -eq 1 -and $r.Problems[0] -match 'alpha is under GPL, which ADR-0014 refuses' }

  $t = New-Tree @((Row 'alpha' 'MIT')) @('alpha') @{ alpha = "GNU GENERAL PUBLIC LICENSE`nVersion 3" }
  $r = Invoke-LicenseCheck -Root $t.Root -SourceDirs $t.Sources
  Test-That 'code under the GPL recorded as MIT fails on its licence file' { $r.Problems.Count -eq 1 -and $r.Problems[0] -match '^alpha: LICENSE is under GPL' }

  $t = New-Tree @((Row 'alpha' 'MIT')) @('alpha') @{ alpha = 'Redistribution and use in source and binary forms' }
  $r = Invoke-LicenseCheck -Root $t.Root -SourceDirs $t.Sources
  Test-That 'an allowed licence the row does not name is a wrong row' { $r.Problems.Count -eq 1 -and $r.Problems[0] -match "alpha: LICENSE reads as BSD.*says 'MIT'" }

  $t = New-Tree @((Row 'alpha' 'MIT')) @('alpha')
  New-Item -ItemType Directory -Force -Path (Join-Path $t.Root 'third_party/vendored_thing') | Out-Null
  $r = Invoke-LicenseCheck -Root $t.Root
  Test-That 'a directory vendored under third_party/ needs a row too' { @($r.Problems | Where-Object { $_ -match 'third_party/vendored_thing: vendored code' }).Count -eq 1 }

  $t = New-Tree @("| alpha | 1.0 | MIT | domain/x | FetchContent |") @('alpha')
  Test-That 'a record without the declared-as column is refused with a sentence' {
    try { Invoke-LicenseCheck -Root $t.Root | Out-Null; $false } catch { $_.Exception.Message -match 'declared or vendored as' }
  }

  # Ported sources (T86): the record's "Ported, not vendored" table against the script's list, both
  # ways, and the notice in each file.
  $notice = 'Permission to use, copy, modify, and distribute this'
  function New-PortTree([string[]]$portRows, [hashtable]$files) {
    $p = New-Tree @((Row 'alpha' 'MIT')) @('alpha')
    $md = Get-Content -Raw (Join-Path $p.Root 'third_party/LICENSES.md')
    $section = (@('', '## Ported, not vendored', '', '| Work | Version | License | What was ported | Ported into |', '|---|---|---|---|---|') + $portRows) -join "`n"
    $md.Replace("`n## Consulted, not vendored", "$section`n`n## Consulted, not vendored") | Set-Content (Join-Path $p.Root 'third_party/LICENSES.md')
    foreach ($rel in $files.Keys) {
      $f = Join-Path $p.Root $rel
      New-Item -ItemType Directory -Force -Path (Split-Path $f) | Out-Null
      $files[$rel] | Set-Content $f
    }
    return $p.Root
  }
  function PortRow([string]$path) { "| a work | 1.0 | its notice | a function | ``$path`` (``the_function``) |" }
  $withNotice = "// $notice`n// software is freely granted, provided that this notice`n// is preserved."
  $portRoot = New-PortTree @((PortRow 'core/x/a.h'), (PortRow 'domain/y/b.cpp')) @{ 'core/x/a.h' = $withNotice; 'domain/y/b.cpp' = $withNotice }
  $list = @(@{ Path = 'core/x/a.h'; Notice = $notice }, @{ Path = 'domain/y/b.cpp'; Notice = $notice })
  Test-That 'every listed port recorded and carrying its notice is clean, and the main record still reads one row' {
    @(Test-PortedSources -Root $portRoot -Ported $list).Count -eq 0 -and @((Invoke-LicenseCheck -Root $portRoot).Rows).Count -eq 1
  }
  $r = @(Test-PortedSources -Root $portRoot -Ported ($list + @(@{ Path = 'core/x/c.h'; Notice = $notice })))
  Test-That 'a port in the list with no row on the page fails, naming the file' {
    @($r | Where-Object { $_ -match '^core/x/c\.h: listed as a port .* has no row naming it' }).Count -eq 1
  }
  $r = @(Test-PortedSources -Root $portRoot -Ported @($list[0]))
  Test-That 'a row on the page naming no port in the list fails, naming its line' {
    $r.Count -eq 1 -and $r[0] -match '^third_party/LICENSES\.md:\d+: records `domain/y/b\.cpp` as a port'
  }
  $portRoot = New-PortTree @((PortRow 'core/x/a.h')) @{ 'core/x/a.h' = '// the notice was dropped' }
  $r = @(Test-PortedSources -Root $portRoot -Ported @($list[0]))
  Test-That 'a listed port whose file no longer holds its notice fails' {
    $r.Count -eq 1 -and $r[0] -match '^core/x/a\.h: .* does not hold it'
  }
  $portRoot = New-PortTree @() @{}
  Test-That 'a page with no ported section and an empty list is clean' { @(Test-PortedSources -Root $portRoot -Ported @()).Count -eq 0 }

  # Routines that follow a source (T456): the credit tag in the code against the section's table,
  # both ways, and the notice each licence asks to be kept.
  $mitText = "Permission is hereby granted, free of`ncharge, to any person obtaining a copy"
  $bsdText = "Redistribution and use in source and binary forms, with or without`nmodification, are permitted"
  $fence = '```'
  $heads = "**beta kit**, whose text stands alone:`n`n$fence`nCopyright (c) 2013 B. Author`n`n$bsdText`n$fence`n"
  $shared = "**The works taken under the MIT License**, one text:`n`n$fence`nalpha-hash:`nCopyright 2014-2019 A. Author`n`ngamma noise:`nC. Author (no copyright line)`n`n$mitText`n$fence`n"
  $alphaRow = '| alpha-hash, `src/alpha.c` (A. Author; example.invalid) | v1 | Apache-2.0 OR MIT, taken under MIT: Copyright 2014-2019 A. Author | a hash | `core/x/a.h` (`alpha_mix`) and its mirror `core/x/tests/a_reference.h` |'
  $betaRow = '| beta kit, `beta.py` (B. Author) | v2 | BSD-3-Clause: Copyright (c) 2013 B. Author | a model | `domain/y/b.cpp` (`beta_model`) |'
  $gammaRow = '| "gamma noise" (C. Author; example.invalid) | an article | MIT, by the site''s index | a noise | `domain/y/b.cpp` (`gamma_noise`) |'
  $deltaRow = '| delta, `delta.c` (D. Author) | v1 | The Unlicense (public domain); it asks for no notice | a mixer | `core/x/a.h` (`delta_mix`) |'
  $allRows = @($alphaRow, $betaRow, $gammaRow, $deltaRow)
  $headerFile = "// A hash, after A. Author's.`n// engine-credit: alpha-hash`ninline u32 alpha_mix(u32 x) {`n  return x;`n}`n`n// engine-credit: delta`ntemplate <typename T>`n[[nodiscard]] constexpr T delta_mix(`n    T x) {`n  return x;`n}"
  $sourceFile = "// engine-credit: beta kit`nf64 beta_model(f64 z) { return z; }`n// engine-credit: gamma noise`nf32 gamma_noise(f32 x) { return x; }"
  function New-CreditTree([string[]]$creditRows, [string]$notices, [hashtable]$files = @{}) {
    $p = New-Tree @((Row 'alpha' 'MIT')) @('alpha')
    $md = Get-Content -Raw (Join-Path $p.Root 'third_party/LICENSES.md')
    $section = (@('', '## Routines that follow a source', '', 'Prose.', '', '| Work | Version | License | What follows it | Where |', '|---|---|---|---|---|') + $creditRows + @('', '### The notices', '', $notices)) -join "`n"
    $md.Replace("`n## Consulted, not vendored", "$section`n## Consulted, not vendored") | Set-Content (Join-Path $p.Root 'third_party/LICENSES.md')
    $all = @{ 'core/x/a.h' = $headerFile; 'core/x/tests/a_reference.h' = "// engine-credit: alpha-hash`ninline u32 mix(u32 x) { return x; }"; 'domain/y/b.cpp' = $sourceFile }
    foreach ($rel in $files.Keys) { $all[$rel] = $files[$rel] }
    foreach ($rel in $all.Keys) {
      if ($null -eq $all[$rel]) { continue }
      $f = Join-Path $p.Root $rel
      New-Item -ItemType Directory -Force -Path (Split-Path $f) | Out-Null
      $all[$rel] | Set-Content $f
    }
    return $p.Root
  }
  function Get-CreditProblems([string]$at, [string[]]$pageOnly = @()) { return (Test-FollowedSources -Root $at -PageOnly $pageOnly).Problems }

  $creditRoot = New-CreditTree $allRows ($heads + $shared)
  $whole = Test-FollowedSources -Root $creditRoot
  Test-That 'every credit recorded, with its notice, is clean: a notice of its own, a shared one, and none for public domain' {
    @($whole.Problems).Count -eq 0 -and @($whole.Rows).Count -eq 4 -and @($whole.Credits).Count -eq 5
  }
  Test-That 'the section is read by neither the record nor the ported list' {
    @((Invoke-LicenseCheck -Root $creditRoot).Rows).Count -eq 1 -and @(Test-PortedSources -Root $creditRoot -Ported @()).Count -eq 0
  }

  $creditRoot = New-CreditTree @($betaRow, $gammaRow, $deltaRow) ($heads + $shared)
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag whose work has no row fails, naming the file, the line and the routine' {
    $r.Count -eq 2 -and $r[0] -match '^core/x/a\.h:2: the tag above `inline u32 alpha_mix\(u32 x\) \{` credits `alpha-hash`, .* has no row of that name' -and
    $r[1] -match '^core/x/tests/a_reference\.h:1: '
  }
  # The script itself, over that tree: the refusal is printed and the exit code is the verdict.
  $printed = (& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'license-check.ps1') -Root $creditRoot *>&1 | Out-String -Width 4096)
  $code = $LASTEXITCODE
  Test-That 'the script prints a missing credit and exits 1' { $code -eq 1 -and $printed -match 'license-check: core/x/a\.h:2: the tag above' }

  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'systems/z/c.slang' = "// engine-credit: delta`nuint other(uint x) { return x; }" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag in a file its work''s row does not name fails' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/c\.slang:1: the tag above `uint other\(uint x\) .* does not name this file'
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/a.h' = "$headerFile`n// engine-credit: delta`nu32 unlisted(u32 x) { return x; }" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag over a routine the row does not name, in a file whose routines it names, fails' {
    $r.Count -eq 1 -and $r[0] -match '^core/x/a\.h:\d+: the tag above `u32 unlisted\(u32 x\) .* names only delta_mix in this file'
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/a.h' = "$headerFile`n// engine-credit: delta`nu32 caller(u32 x) { return delta_mix(x); }  // delta_mix" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a routine that only calls one the row names is not that one' {
    $r.Count -eq 1 -and $r[0] -match '^core/x/a\.h:\d+: the tag above `u32 caller\(u32 x\) .* names only delta_mix in this file'
  }
  $creditRoot = New-CreditTree (@($alphaRow.Replace('(`alpha_mix`)', '(`alpha_mix`, `alpha_next`)')) + $allRows[1..3]) ($heads + $shared) @{ 'core/x/a.h' = "$headerFile`nu32 alpha_next(u32 x) { return alpha_mix(x); }" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a second routine the row names, with no tag of its own, fails though the file has one' {
    $r.Count -eq 1 -and $r[0] -match '^third_party/LICENSES\.md:\d+: alpha-hash is credited for `alpha_next` in `core/x/a\.h`, and none of the file''s'
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/d.h' = "// The mix is delta's (engine-credit: delta).`nu32 d(u32 x) { return x; }" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag inside a sentence is refused rather than passed over' { $r.Count -eq 1 -and $r[0] -match '^core/x/d\.h:1: an engine-credit tag above `u32 d\(u32 x\) .* not written as one' }
  $nearly = [ordered]@{
    'in a string'                   = 'const char* k_text = "// engine-credit: delta";'
    'in a block comment'            = '/* engine-credit: delta */'
    'on a block comment''s own line' = "/*`n * engine-credit: delta`n */"
    'after code'                    = 'u32 before(); // engine-credit: delta'
    'before a lint marker'          = '// engine-credit: delta engine-lint: allow-libm no byte'
    'after a lint marker'           = '// engine-lint: allow-libm no byte engine-credit: delta'
    'misspelt'                      = '// engine-credits: delta'
    'with another joint'            = '// engine_credit: delta'
    'with no work'                  = '// engine-credit:'
  }
  foreach ($how in $nearly.Keys) {
    $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/d.h' = "$($nearly[$how])`nu32 d(u32 x) { return x; }" }
    $r = @(Get-CreditProblems $creditRoot)
    Test-That "a tag $how is refused" { $r.Count -eq 1 -and $r[0] -match '^core/x/d\.h:[12]: an engine-credit tag.* not written as one' }
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/a.h' = "$headerFile`n// engine-credit: delta" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag with no code under it fails' { $r.Count -eq 1 -and $r[0] -match '^core/x/a\.h:\d+: the tag credits `delta` and no code follows it' }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{
    'apps/shell/page.css' = "/* engine-credit: delta */`nb { top: 0; }"; 'domain/y/c.hlsl' = "// engine-credit: delta`nuint c(uint x) { return x; }"
    'tools/t/third_party/copy.h' = '// engine-credit: nobody'; 'docs/page.md' = 'engine-credit: nobody'
  }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a style sheet and a shader of another language are read; vendored code and pages are not' {
    $r.Count -eq 2 -and $r[0] -match '^apps/shell/page\.css:1: .* not written as one' -and $r[1] -match '^domain/y/c\.hlsl:1: .* does not name this file'
  }
  # A file in an older encoding, with a byte that is not UTF-8 before the tag, and one with a mark and
  # Windows line ends: the tag is ASCII, and is found in both.
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/d.h' = 'u32 d();'; 'core/x/e.h' = 'u32 e();' }
  $tagged = "// engine-credit: delta`r`nu32 f(u32 x) { return x; }`r`n"
  [IO.File]::WriteAllBytes((Join-Path $creditRoot 'core/x/d.h'), [byte[]](@(0x2F, 0x2F, 0x20, 0xE9, 0x0A) + [Text.Encoding]::ASCII.GetBytes($tagged)))
  [IO.File]::WriteAllBytes((Join-Path $creditRoot 'core/x/e.h'), [byte[]](@(0xEF, 0xBB, 0xBF) + [Text.Encoding]::ASCII.GetBytes($tagged)))
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag is found in a file that is not UTF-8, and behind a byte order mark' {
    $r.Count -eq 2 -and $r[0] -match '^core/x/d\.h:2: .* `delta`, .* does not name this file' -and $r[1] -match '^core/x/e\.h:1: .* does not name this file'
  }

  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/tests/a_reference.h' = $null }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a row naming a file that is gone fails, naming its line' {
    $r.Count -eq 1 -and $r[0] -match '^third_party/LICENSES\.md:\d+: alpha-hash is credited in `core/x/tests/a_reference\.h`, and there is no such file'
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'domain/y/b.cpp' = $sourceFile.Replace('f32 gamma_noise(', "// gamma_noise was here`n/* and gamma_noise`n   here */`nf32 renamed(") }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a row naming a routine that is gone fails, though a comment still names it' {
    @($r | Where-Object { $_ -match '^third_party/LICENSES\.md:\d+: gamma noise is credited for `gamma_noise` in `domain/y/b\.cpp`, whose code has no such name' }).Count -eq 1
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/tests/a_reference.h' = "// As alpha_mix, after A. Author's alpha-hash.`ninline u32 mix(u32 x) { return x; }" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a row naming a file with no tag fails' { $r.Count -eq 1 -and $r[0] -match 'alpha-hash is credited in `core/x/tests/a_reference\.h`, and no comment there carries' }
  Test-That 'unless the file is listed as credited on the page alone' { @(Get-CreditProblems $creditRoot @('core/x/tests/a_reference.h')).Count -eq 0 }
  $r = @(Get-CreditProblems $creditRoot @('core/x/tests/a_reference.h', 'core/x/a.h', 'core/x/nobody.h'))
  Test-That 'a file listed so that carries a tag, or that no row names, fails' {
    $r.Count -eq 2 -and $r[0] -match '^core/x/a\.h: .* carries a tag' -and $r[1] -match '^core/x/nobody\.h: .* no row of'
  }

  $creditRoot = New-CreditTree $allRows $shared
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a licence that asks for its notice, with none kept, fails, naming the work and its file' {
    $r.Count -eq 1 -and $r[0] -match '^third_party/LICENSES\.md:\d+: beta kit is under BSD, .*"The notices" holds none for it \(routines in domain/y/b\.cpp\)'
  }
  $creditRoot = New-CreditTree $allRows ($heads.Replace($bsdText, 'All rights reserved.') + $shared)
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a notice that lost the licence''s text fails' { $r.Count -eq 1 -and $r[0] -match 'beta kit .* does not hold the text of BSD' }
  $creditRoot = New-CreditTree $allRows ($heads + $shared.Replace('Copyright 2014-2019 A. Author', 'A. Author'))
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a notice that lost the copyright line its row gives fails' { $r.Count -eq 1 -and $r[0] -match 'alpha-hash .* holds no copyright line of 2014-2019 A,' }
  $twoHolders = $betaRow.Replace('Copyright (c) 2013 B. Author', 'Copyright (c) 2013 B. Author; Copyright (c) 2008 Z Institute')
  $creditRoot = New-CreditTree @($alphaRow, $twoHolders, $gammaRow, $deltaRow) ($heads + $shared)
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a notice that kept one of two copyright lines fails, naming the lost one' { $r.Count -eq 1 -and $r[0] -match 'beta kit .* holds no copyright line of 2008 Z,' }

  $creditRoot = New-CreditTree ($allRows[0..2] + $deltaRow.Replace('The Unlicense (public domain); it asks for no notice', 'GPL-3.0')) ($heads + $shared)
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a work under a licence the policy refuses fails' { $r.Count -eq 1 -and $r[0] -match 'delta is under GPL, which ADR-0014 refuses' }

  # A work whose source grants nothing for the routine: marked to be rewritten, it is held and named,
  # and it does not fail.
  $owedRow = '| epsilon map, `e.hlsl` (E. Author) | v1 | **All rights reserved, to be rewritten**: the file''s own line; the repository is MIT, Copyright (c) 2020 E. Author | a mapping | `systems/z/e.slang` (`epsilon_map`) |'
  $owedFile = "// These lines are to be rewritten.`n// engine-credit: epsilon map`nfloat epsilon_map(float x) { return x; }"
  $creditRoot = New-CreditTree ($allRows + $owedRow) ($heads + $shared) @{ 'systems/z/e.slang' = $owedFile }
  $owed = Test-FollowedSources -Root $creditRoot
  Test-That 'a work marked to be rewritten passes with its row and tag, and the summary names it and its file' {
    @($owed.Problems).Count -eq 0 -and (Get-FollowedSummary -Followed $owed) -cmatch '^6 credits to 5 followed works, .* except 1 TO BE REWRITTEN, .*: epsilon map \(systems/z/e\.slang\)$'
  }
  Test-That 'with none marked, the summary speaks of none' { (Get-FollowedSummary -Followed $whole) -notmatch '(?i)rewritten' }
  $creditRoot = New-CreditTree ($allRows + $owedRow) ($heads + $shared) @{ 'systems/z/e.slang' = 'float epsilon_map(float x) { return x; }' }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'the mark does not excuse a missing tag' { $r.Count -eq 1 -and $r[0] -match 'epsilon map is credited in `systems/z/e\.slang`, and no comment there carries' }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'systems/z/e.slang' = $owedFile }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'nor a missing row, whatever the comment says' { $r.Count -eq 1 -and $r[0] -match '^systems/z/e\.slang:2: .* has no row of that name' }
  $creditRoot = New-CreditTree ($allRows + $owedRow.Replace('**All rights reserved, to be rewritten**', 'All rights reserved, to be rewritten')) ($heads + $shared) @{ 'systems/z/e.slang' = $owedFile }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'all rights reserved without the mark is refused, though the cell also names MIT' {
    $r.Count -eq 1 -and $r[0] -match 'epsilon map is under proprietary, which ADR-0014 refuses'
  }

  # What ends such a routine is its roadmap row, never a date: the mark over it, its line in
  # tools/rewrite-exemptions.txt, the record's mark and docs/roadmap.md, held to each other. The tree
  # has two marked routines: one a work of the record, one that no row records.
  $rowedCell = $owedRow.Replace('to be rewritten**', 'to be rewritten (R7)**')
  $rowedFile = "// These lines are to be rewritten.`n// engine-credit: epsilon map`n// engine-rewrite: R7 its source reserves all rights`nfloat epsilon_map(float x) { return x; }"
  $bareFile = "// engine-rewrite: R8 no terms could be read`nvoid zeta_hash(u32& x) { x += 1u; }"
  $listText = "# a comment`n`nsystems/z/e.slang epsilon_map: R7 its source reserves all rights`nsystems/z/t.cpp zeta_hash: R8 no terms could be read`n"
  function RoadmapText([string]$seventh, [string]$eighth) {
    $lines = @('# Roadmap', '', '| State | Meaning |', '|---|---|', '| done | closed |', '',
      '| # | Item | State | Depends on | Effort | Reasoning | Where |', '|---|---|---|---|---|---|---|')
    if ($seventh) { $lines += "| R7 | A mapping, \| and a pipe in its text | $seventh | | S | research | [a](a.md) |" }
    if ($eighth) { $lines += "| R8 | A hash; R9 is named here and is no row | $eighth | | S | research | [a](a.md) |" }
    return ($lines -join "`n") + "`n"
  }
  # A file given as $null is not written, as New-CreditTree has it.
  function New-RewriteTree([hashtable]$change = @{}, [string]$row = $rowedCell) {
    $files = @{
      'systems/z/e.slang' = $rowedFile; 'systems/z/t.cpp' = $bareFile
      'tools/rewrite-exemptions.txt' = $listText; 'docs/roadmap.md' = (RoadmapText 'open' 'in progress (2026-12-25: begun)')
    }
    foreach ($rel in $change.Keys) { $files[$rel] = $change[$rel] }
    return New-CreditTree ($allRows + $row) ($heads + $shared) $files
  }
  function Get-RewriteProblems([string]$at) {
    $followed = Test-FollowedSources -Root $at
    if (@($followed.Problems).Count -gt 0) { throw "the fixture's credits are not clean: $($followed.Problems -join ' ')" }
    return @(Test-RewriteMarks -Root $at -Followed $followed)
  }

  $rewriteRoot = New-RewriteTree
  $marked = Test-FollowedSources -Root $rewriteRoot
  Test-That 'a mark whose row is open and one whose row is in progress pass, each with its line' {
    @($marked.Problems).Count -eq 0 -and @($marked.Rewrites).Count -eq 2 -and @(Get-RewriteProblems $rewriteRoot).Count -eq 0
  }
  Test-That 'the summary counts the marked routines, whole and by row' {
    (Get-RewriteSummary -Followed $marked) -ceq '2 routines marked to be rewritten (1 by R7, 1 by R8)' -and
    (Get-RewriteSummary -Followed $whole) -ceq '0 routines marked to be rewritten'
  }
  $rewriteRoot = New-RewriteTree @{ 'systems/z/t.cpp' = "// engine-rewrite: R8 said once`n$bareFile" }
  Test-That 'and counts a routine marked twice once' {
    (Get-RewriteSummary -Followed (Test-FollowedSources -Root $rewriteRoot)) -ceq '2 routines marked to be rewritten (1 by R7, 1 by R8)'
  }

  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText 'done (2026-12-26)' 'open') }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark whose row is done fails, naming the file, the line, the routine and the row' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/e\.slang:3: the mark above `float epsilon_map\(float x\) .* names R7, which is done, and the routine is still marked'
  }
  $printed = (& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'license-check.ps1') -Root $rewriteRoot *>&1 | Out-String -Width 4096)
  $code = $LASTEXITCODE
  Test-That 'the script prints it and exits 1' { $code -eq 1 -and $printed -match 'license-check: systems/z/e\.slang:3: the mark above .* names R7, which is done' }
  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText '' 'open') }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark whose row the roadmap does not have fails' { $r.Count -eq 1 -and $r[0] -match '^systems/z/e\.slang:3: the mark above .* names R7, and docs/roadmap\.md has no such row' }
  $rewriteRoot = New-RewriteTree @{
    'systems/z/t.cpp' = $bareFile.Replace('R8', 'R9'); 'tools/rewrite-exemptions.txt' = $listText.Replace('R8', 'R9')
  }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'an id that a row only mentions is no row' { $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:1: .* names R9, and docs/roadmap\.md has no such row' }
  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = $null }
  Test-That 'with no roadmap, every mark fails' { @(Get-RewriteProblems $rewriteRoot | Where-Object { $_ -match 'has no such row' }).Count -eq 2 }
  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText 'blocked by a paper nobody can open' 'blocked (the test is being read again)') }
  Test-That 'a mark whose row is blocked passes: it is still owed' { @(Get-RewriteProblems $rewriteRoot).Count -eq 0 }
  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText 'in progress' 'in progress: the method is written') }
  Test-That 'a mark whose row is in progress passes, however the cell goes on' { @(Get-RewriteProblems $rewriteRoot).Count -eq 0 }
  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText 'open' 'deferred until the test is read again') }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark whose row is deferred fails, and the message says whose a stay is to grant' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:1: the mark above `void zeta_hash\(.* names R8, which is deferred: .* the owner''s to grant'
  }
  $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText 'open' 'finished') }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a row whose state the page does not define fails' { $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:1: .* names R8, whose state in docs/roadmap\.md is none the page defines' }
  foreach ($unknown in 'finished', 'opened (2026-12-25)', 'Blocked') {
    $rewriteRoot = New-RewriteTree @{ 'docs/roadmap.md' = (RoadmapText 'open' $unknown) }
    $r = @(Get-RewriteProblems $rewriteRoot)
    Test-That "and the message names the state: $unknown" { $r.Count -eq 1 -and $r[0].EndsWith("is none the page defines: ""$unknown""") }
  }

  $badLines = [ordered]@{
    'with no reason'      = 'systems/z/t.cpp zeta_hash: R8'
    'with no row'         = 'systems/z/t.cpp zeta_hash: no terms could be read'
    'that names no routine' = 'systems/z/t.cpp: R8 no terms could be read'
  }
  foreach ($how in $badLines.Keys) {
    $rewriteRoot = New-RewriteTree @{ 'tools/rewrite-exemptions.txt' = $listText.Replace('systems/z/t.cpp zeta_hash: R8 no terms could be read', $badLines[$how]) }
    $r = @(Get-RewriteProblems $rewriteRoot)
    Test-That "a line of the list $how is refused, and excuses nothing" {
      $r.Count -eq 2 -and $r[0] -match '^tools/rewrite-exemptions\.txt:4: a line is "<file> <routine>: <roadmap row> <reason>"' -and
      $r[1] -match '^systems/z/t\.cpp:1: the mark above .* has no line in tools/rewrite-exemptions\.txt'
    }
  }
  $rewriteRoot = New-RewriteTree @{ 'tools/rewrite-exemptions.txt' = "$($listText)systems/z/t.cpp zeta_hash: R8 said again`n" }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a routine listed twice fails' { $r.Count -eq 1 -and $r[0] -match '^tools/rewrite-exemptions\.txt:5: `zeta_hash` in systems/z/t\.cpp is listed twice \(the first is at line 4\)' }
  $rewriteRoot = New-RewriteTree @{ 'tools/rewrite-exemptions.txt' = $null }
  Test-That 'with no list, every mark fails' { @(Get-RewriteProblems $rewriteRoot | Where-Object { $_ -match 'has no line in tools/rewrite-exemptions\.txt' }).Count -eq 2 }
  $rewriteRoot = New-RewriteTree @{ 'systems/z/t.cpp' = "$bareFile`n// engine-rewrite: R8 no terms could be read`nvoid eta_hash(u32& x) { zeta_hash(x); }" }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark with no line fails, though its file has a line for another routine that it calls' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:3: the mark above `void eta_hash\(.* has no line in tools/rewrite-exemptions\.txt: add "systems/z/t\.cpp <routine>: R8 <reason>"'
  }
  $parameterFile = "// engine-rewrite: R8 no terms could be read`nvoid other(u32 zeta_hash) { zeta_hash += 1u; }"
  $rewriteRoot = New-RewriteTree @{ 'systems/z/t.cpp' = "$bareFile`n$parameterFile" }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark with no line fails, though a parameter of its routine has a listed routine''s name' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:3: the mark above `void other\(u32 zeta_hash\) .* has no line in tools/rewrite-exemptions\.txt'
  }
  $rewriteRoot = New-RewriteTree @{ 'systems/z/t.cpp' = $parameterFile }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'nor does such a parameter keep the line of a routine that is gone' {
    $r.Count -eq 2 -and $r[0] -match '^systems/z/t\.cpp:1: .* has no line in' -and $r[1] -match '^tools/rewrite-exemptions\.txt:4: no `engine-rewrite` mark stands over `zeta_hash` .* no longer needed'
  }
  foreach ($part in 'eta_hash', 'zeta_ha') {
    $rewriteRoot = New-RewriteTree @{ 'tools/rewrite-exemptions.txt' = $listText.Replace('zeta_hash: R8', "${part}: R8") }
    $r = @(Get-RewriteProblems $rewriteRoot)
    Test-That "a line for $part is not one for zeta_hash, whose name holds it" {
      $r.Count -eq 2 -and $r[0] -match '^systems/z/t\.cpp:1: the mark above `void zeta_hash\(.* has no line in' -and $r[1] -match "^tools/rewrite-exemptions\.txt:4: no ``engine-rewrite`` mark stands over ``$part`` "
    }
  }
  $rewriteRoot = New-RewriteTree @{ 'tools/rewrite-exemptions.txt' = $listText.Replace('zeta_hash: R8', 'zeta_hash: R7') }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark and a line that name different rows fail' { $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:1: .* names R8, and its line \(tools/rewrite-exemptions\.txt:4\) names R7' }

  $gone = [ordered]@{
    'whose routine no longer carries the mark' = @{ 'systems/z/t.cpp' = 'void zeta_hash(u32& x) { x += 1u; }' }
    'whose routine is gone'                    = @{ 'systems/z/t.cpp' = 'void other(u32& x) { x += 1u; }' }
    'whose file is gone'                       = @{ 'systems/z/t.cpp' = $null }
  }
  foreach ($how in $gone.Keys) {
    $rewriteRoot = New-RewriteTree $gone[$how]
    $r = @(Get-RewriteProblems $rewriteRoot)
    $why = if ($how -match 'file') { 'there is no file systems/z/t\.cpp' } else { 'no `engine-rewrite` mark stands over `zeta_hash` in systems/z/t\.cpp' }
    Test-That "a line $how is refused as no longer needed" { $r.Count -eq 1 -and $r[0] -match "^tools/rewrite-exemptions\.txt:4: $why, so the line is no longer needed" }
  }

  $badMarks = [ordered]@{
    'with no reason'    = '// engine-rewrite: R8'
    'with no row'       = '// engine-rewrite: no terms could be read'
    'in a sentence'     = '// To be replaced (engine-rewrite: R8 no terms could be read).'
    'after code'        = 'u32 before(); // engine-rewrite: R8 no terms could be read'
    'beside a credit'   = '// engine-rewrite: R8 no terms could be read engine-credit: delta'
    'misspelt'          = '// engine_rewrite: R8 no terms could be read'
  }
  foreach ($how in $badMarks.Keys) {
    $rewriteRoot = New-RewriteTree @{ 'systems/z/t.cpp' = "$($badMarks[$how])`nvoid zeta_hash(u32& x) { x += 1u; }" }
    $r = @(Get-RewriteProblems $rewriteRoot)
    Test-That "a mark $how is refused, and its line stands for nothing" {
      $r.Count -eq 2 -and $r[0] -match '^systems/z/t\.cpp:1: an engine-rewrite mark above `void zeta_hash\(.* not written as one' -and $r[1] -match '^tools/rewrite-exemptions\.txt:4: .* no longer needed'
    }
  }
  $rewriteRoot = New-RewriteTree @{ 'systems/z/t.cpp' = "$bareFile`n// engine-rewrite: R8 no terms could be read" }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark with no code under it fails' { $r.Count -eq 1 -and $r[0] -match '^systems/z/t\.cpp:3: the mark names R8 and no code follows it' }

  $rewriteRoot = New-RewriteTree @{} $owedRow
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark in the record that names no row fails' { $r.Count -eq 1 -and $r[0] -match '^third_party/LICENSES\.md:\d+: epsilon map is marked to be rewritten and the mark names no roadmap row' }
  $rewriteRoot = New-RewriteTree @{} $rowedCell.Replace('(R7)', '(R8)')
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a mark in the record that names another row than its routine''s fails' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/e\.slang:2: `float epsilon_map\(.* follows epsilon map, .* marks to be rewritten by R8, and no `engine-rewrite: R8` mark stands over it'
  }
  $rewriteRoot = New-RewriteTree @{ 'systems/z/e.slang' = $owedFile; 'tools/rewrite-exemptions.txt' = $listText.Replace('systems/z/e.slang epsilon_map: R7 its source reserves all rights', '') }
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'a routine of a work the record marks, with no mark of its own, fails' { $r.Count -eq 1 -and $r[0] -match '^systems/z/e\.slang:2: .* no `engine-rewrite: R7` mark stands over it' }
  $rewriteRoot = New-RewriteTree @{ 'systems/z/e.slang' = "$rowedFile`n// engine-credit: epsilon map`nfloat epsilon_next(float x) { return x; }" } $rowedCell.Replace('(`epsilon_map`)', '(`epsilon_map`, `epsilon_next`)')
  $r = @(Get-RewriteProblems $rewriteRoot)
  Test-That 'and a mark over another routine of the same file and work does not answer for it' {
    $r.Count -eq 1 -and $r[0] -match '^systems/z/e\.slang:5: `float epsilon_next\(.* no `engine-rewrite: R7` mark stands over it'
  }

  $creditRoot = New-CreditTree ($allRows + $deltaRow.Replace('| delta,', '| Delta,')) ($heads + $shared)
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'two rows whose names differ by case alone are one work named twice, and fail' {
    @($r | Where-Object { $_ -match '^third_party/LICENSES\.md:\d+: a second row named `Delta` \(the first is at line \d+, as `delta`\)' }).Count -eq 1
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/tests/a_reference.h' = "// engine-credit: Alpha-Hash`ninline u32 mix(u32 x) { return x; }" }
  $r = @(Get-CreditProblems $creditRoot)
  Test-That 'a tag that spells the work another way than its row fails from both sides' {
    $r.Count -eq 2 -and $r[0] -match '^core/x/tests/a_reference\.h:1: .* credits `Alpha-Hash`, .* has no row of that name' -and $r[1] -match 'alpha-hash is credited in .* no comment there carries'
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared) @{ 'core/x/e.h' = "// The method is E. Author's, ""A paper"", 2005: its equation 2.4, and none of its text.`nf64 update(f64 a) { return a; }" }
  Test-That 'a comment that only cites a paper is no finding' { @(Get-CreditProblems $creditRoot).Count -eq 0 }
  $creditRoot = New-CreditTree @() ''
  (Get-Content -Raw (Join-Path $creditRoot 'third_party/LICENSES.md')) -replace '(?s)## Routines that follow a source.*?(?=## Consulted)', '' | Set-Content (Join-Path $creditRoot 'third_party/LICENSES.md')
  Test-That 'with the section gone, every tag fails' { @(Get-CreditProblems $creditRoot | Where-Object { $_ -match 'has no row of that name' }).Count -eq 5 }

  # What cannot be read stops the check: a page of another shape, a page and a source held open.
  $creditRoot = New-CreditTree @('| alpha-hash | v1 | MIT | `core/x/a.h` |') ($heads + $shared)
  Test-That 'a row with a column missing stops the check with a sentence' {
    try { Test-FollowedSources -Root $creditRoot | Out-Null; $false } catch { $_.Exception.Message -match 'a row of 4 cells where the table has 5' }
  }
  $creditRoot = New-CreditTree $allRows ($heads + $shared)
  foreach ($held in 'core/x/a.h', 'third_party/LICENSES.md') {
    $lock = [IO.File]::Open((Join-Path $creditRoot $held), 'Open', 'ReadWrite', 'None')
    try {
      Test-That "a file it cannot read is a failure and not a pass: $held" { try { Test-FollowedSources -Root $creditRoot | Out-Null; $false } catch { $true } }
    } finally { $lock.Dispose() }
  }
} finally {
  Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
}

Write-Host 'this tree'
$printed = (Invoke-TestScript (Join-Path $PSScriptRoot 'license-check.ps1') -Root $Root).Out
$code = $LASTEXITCODE
Test-That 'its record, declarations, vendored code, ports and credits pass the check' { $code -eq 0 }
# A fixture's tree has none of the ports the script lists, so the clean run's last line is read here.
Test-That 'and the script''s last line counts the routines marked to be rewritten' { $printed.TrimEnd() -match '; \d+ routines? marked to be rewritten( \(\d+ by [A-Z]\d+(, \d+ by [A-Z]\d+)*\))?$' }
Test-That 'no child was lost after the last check above' { $true }

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
