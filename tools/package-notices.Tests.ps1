#requires -Version 7
<#
.SYNOPSIS
  Tests for the third-party notices a package carries (tools/lib/ThirdPartyNotices.psm1, roadmap
  T458; docs/ci/package-notices.md). Runs under CTest as `tools.package_notices`.

.DESCRIPTION
  The rules over fixture trees written here: a listing file, components with licence files, and a
  build folder in the shape FetchContent leaves (CMakeCache.txt and _deps/<name>-src). Then the two
  package scripts themselves, copied into a fixture tree whose programs are a few bytes and whose
  ctest is a script: the zip holds the notices, and with a licence text gone there is no zip. Then
  the SDK's exporter over the same tree, as far as it goes without starting a program, and a package
  made from the folder it wrote; the whole export is tools/export-game-sdk.Tests.ps1's.

  Then this tree: its record read as a package reads it, and the notices in its ported sources. The
  tree vendors nothing, so every component's own text is in a build's fetched sources: that half runs
  when -BuildDir names a configured build (CTest passes its own), and says so when it does not.

  It owns nothing outside its scratch directory, a fresh one a run, and writes nothing in the tree.

      pwsh tools/package-notices.Tests.ps1 [-BuildDir build/msvc-release]
#>
[CmdletBinding()]
param([string]$BuildDir = '')

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
$PSNativeCommandUseErrorActionPreference = $false
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')
$exe = if ($IsWin) { '.exe' } else { '' }
$dll = if ($IsWin) { '.dll' } else { '.so' }
Import-Module (Join-Path $PSScriptRoot 'lib/ThirdPartyNotices.psm1') -Force
Add-Type -AssemblyName System.IO.Compression.FileSystem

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
    if ($script:Heard) { Write-Host "       the last package script's words, as a check reads them: $($script:Heard.Replace([string][char]27, '<ESC>'))" }
  }
}
$Heard = ''  # Invoke-Package's last Said: the report above drops colour codes, which a check would meet
# The message a call throws, or '' when it does not.
function Get-Refusal([scriptblock]$call) { try { & $call | Out-Null; return '' } catch { return $_.Exception.Message } }

$scratch = Join-Path ([IO.Path]::GetTempPath()) ("engine-package-notices-" + [guid]::NewGuid().ToString('N'))
function Set-File([string]$path, [string]$text) {
  [void][IO.Directory]::CreateDirectory((Split-Path $path -Parent))
  [IO.File]::WriteAllText($path, $text)
}
function Row([string]$name, [string]$license, [string]$declared = "``$name``", [string]$how = 'FetchContent') { "| $name | 1.0 | $license | domain/x | $how | $declared |" }
$header = @('| Component | Version | License | Used by | How obtained | Declared as |', '|---|---|---|---|---|---|')

# A tree with a listing, and its build: -Deps is name -> (relative path -> text), -Absent the names
# the cache says were fetched and whose sources are gone.
function New-Tree([string[]]$Rows, [hashtable]$Deps = @{}, [string[]]$Absent = @(), [string[]]$Before = @(), [string[]]$After = @()) {
  $t = Join-Path $scratch ([guid]::NewGuid().ToString('N'))
  $build = Join-Path $t 'build/fixture-release'
  Set-File (Join-Path $t 'third_party/LICENSES.md') ((@('# Third-party components', '') + $Before + $header + $Rows + @('') + $After) -join "`n")
  $cache = @('CMAKE_BUILD_TYPE:STRING=Release')
  foreach ($name in @($Deps.Keys) + $Absent) { $cache += "FETCHCONTENT_SOURCE_DIR_$($name.ToUpperInvariant()):PATH=" }
  Set-File (Join-Path $build 'CMakeCache.txt') ($cache -join "`n")
  foreach ($name in $Deps.Keys) {
    foreach ($rel in $Deps[$name].Keys) { Set-File (Join-Path $build "_deps/$name-src/$rel") $Deps[$name][$rel] }
  }
  Set-File (Join-Path $t 'LICENSE') 'the engine''s licence'
  Set-File (Join-Path $t 'NOTICE') 'the engine''s notice'
  return [pscustomobject]@{ Root = $t; Build = $build; Out = (Join-Path $t 'stage'); Notices = (Join-Path $t 'stage/third_party') }
}
function Write-Notices([object]$tree) { Write-ThirdPartyNotices -Root $tree.Root -BuildDir $tree.Build -Destination $tree.Out }
function Read-Out([object]$tree, [string]$rel) { [IO.File]::ReadAllText((Join-Path $tree.Notices $rel)) }

$mit = "MIT License`n`nCopyright (c) 2020 Alpha`n`nPermission is hereby granted, free of charge, to any person obtaining a copy"
$zlib = "Copyright (c) 2021 Beta`n`nAltered source versions must be plainly marked as such."
$bsd = "Copyright (c) 2019 Gamma`nRedistribution and use in source and binary forms, with or without modification"
$grant = 'Permission to use, copy, modify, and distribute this'

try {
  Write-Host 'what is carried'
  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'beta' 'zlib')) @{ alpha = @{ 'LICENSE' = $mit; 'NOTICE' = 'alpha asks for this too'; 'src/a.cpp' = 'int a;' }; beta = @{ 'LICENSE' = $zlib } }
  $r = Write-Notices $t
  Test-That 'the listing goes in as it is' { (Read-Out $t 'LICENSES.md') -ceq [IO.File]::ReadAllText((Join-Path $t.Root 'third_party/LICENSES.md')) }
  Test-That 'and the engine''s own licence and notice, at the package''s top' {
    [IO.File]::ReadAllText((Join-Path $t.Out 'LICENSE')) -ceq 'the engine''s licence' -and [IO.File]::ReadAllText((Join-Path $t.Out 'NOTICE')) -ceq 'the engine''s notice'
  }
  Test-That 'two components whose files share a name keep one each, in a folder of their own' {
    (Read-Out $t 'licenses/alpha/LICENSE') -ceq $mit -and (Read-Out $t 'licenses/beta/LICENSE') -ceq $zlib
  }
  Test-That 'a NOTICE beside a licence goes in with it' { (Read-Out $t 'licenses/alpha/NOTICE') -ceq 'alpha asks for this too' }
  Test-That 'code does not' { -not (Test-Path (Join-Path $t.Notices 'licenses/alpha/src')) }
  Test-That 'the summary counts them, and the folder passes its own check' { $r.Carried -eq 2 -and $r.Files.Count -eq 7 -and @(Test-ThirdPartyNotices -Folder $t.Out).Count -eq 0 }

  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE.txt' = $mit; 'src/inner/LICENSE-BSD.txt' = $bsd; 'LICENSES/zlib.txt' = $zlib; 'tools/license.py' = 'x' } }
  [void](Write-Notices $t)
  Test-That 'a licence file of a directory within, and a folder of licences, keep their paths' {
    (Read-Out $t 'licenses/alpha/src/inner/LICENSE-BSD.txt') -ceq $bsd -and (Read-Out $t 'licenses/alpha/LICENSES/zlib.txt') -ceq $zlib
  }
  Test-That 'a script named after a licence is not one' { -not (Test-Path (Join-Path $t.Notices 'licenses/alpha/tools')) }

  $charted = "/*`nMIT License`nCopyright (c) 2018 Alpha`n$grant`n*/`n#include <x>`n/*`n * Copyright (c) 2004 Solver`n * Redistribution and use in source and binary forms`n */`nint a;`n"
  $t = New-Tree @((Row 'alpha' 'MIT (alpha) plus BSD-3-Clause (the solver inside it)')) @{ alpha = @{ 'LICENSE' = $mit; 'source/alpha.cpp' = $charted; 'source/copy.cpp' = $charted } }
  [void](Write-Notices $t)
  $inSource = Read-Out $t 'licenses/alpha/notices-in-source.txt'
  Test-That 'a notice kept only in a source''s comment is carried, once, with the file it stands in' {
    $inSource -match 'From source/alpha\.cpp:' -and $inSource -notmatch 'copy\.cpp' -and
    [regex]::Matches($inSource, 'Copyright \(c\) 2004 Solver').Count -eq 1 -and $inSource -notmatch '#include|int a;'
  }

  $rows = @((Row 'host' 'MIT'), (Row 'inner thing' 'MIT (the `deps/inner/LICENSE` file)' 'none of its own: the host row''s checkout'), (Row 'sibling' 'MIT' 'none of its own: the host row''s checkout'))
  $t = New-Tree $rows @{ host = @{ 'LICENSE' = $mit; 'deps/inner/LICENSE' = "$mit, inner" } }
  [void](Write-Notices $t)
  Test-That 'a component inside another''s checkout has the file its row names, or that checkout''s own' {
    (Read-Out $t 'licenses/inner_thing/deps/inner/LICENSE') -ceq "$mit, inner" -and (Read-Out $t 'licenses/sibling/LICENSE') -ceq $mit -and
    -not (Test-Path (Join-Path $t.Notices 'licenses/inner_thing/LICENSE'))
  }

  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'data' 'public domain'), (Row 'off' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit }; data = @{ 'data.c' = 'int d;' } }
  $r = Write-Notices $t
  $index = Read-Out $t 'licenses/index.json' | ConvertFrom-Json
  Test-That 'a component this build did not fetch is named as that, and one in the public domain owes no text' {
    ($index.components.state -join ',') -eq 'carried,public_domain,not_in_this_build' -and ($r.NotInBuild -join ',') -eq 'off'
  }

  $t = New-Tree @((Row 'alpha' 'MIT'))
  Set-File (Join-Path $t.Root 'third_party/alpha/COPYING') $mit
  [void](Write-Notices $t)
  Test-That 'a vendored component''s text comes from its folder under third_party/' { (Read-Out $t 'licenses/alpha/COPYING') -ceq $mit }

  $portTable = @('## Ported, not vendored', '', '| Work | Version | License | What was ported | Ported into |', '|---|---|---|---|---|',
    '| a libm (its makers) | 1.0 | its notice | sine | `core/x/a.h` |', '| a libm (its makers) | 1.1 | its notice | cosine | `core/x/b.h` (`cosine`) |', '')
  $port = "#pragma once`n// Copyright 1993 the makers`n//`n// $grant`n// software is freely granted`nint a;`n"
  foreach ($place in 'after', 'before') {
    $sections = @{ $(if ($place -eq 'after') { 'After' } else { 'Before' }) = $portTable + @('## Another section', '', '| Work | License |', '|---|---|', '| a paper | GPL-3.0 |', '') }
    $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } } @sections
    Set-File (Join-Path $t.Root 'core/x/a.h') $port
    Set-File (Join-Path $t.Root 'core/x/b.h') $port
    [void](Write-Notices $t)
    Test-That "a ported work's notice comes out of the engine source, its section $place the components' table" {
      $text = Read-Out $t 'licenses/a_libm/notices-in-source.txt'
      $text -match '(?s)From core/x/a\.h:\s+// Copyright 1993 the makers.*freely granted' -and $text -match 'From core/x/b\.h:' -and $text -notmatch 'int a;|pragma'
    }
  }

  Write-Host 'what refuses a package'
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
  Remove-Item -LiteralPath (Join-Path $t.Root 'third_party/LICENSES.md')
  $why = Get-Refusal { Write-Notices $t }
  Test-That 'no listing: refused by name, and nothing written' { $why -match 'no third_party/LICENSES\.md' -and -not (Test-Path $t.Out) }

  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'beta' 'zlib')) @{ alpha = @{ 'LICENSE' = $mit }; beta = @{ 'beta.c' = 'int b;' } }
  $why = Get-Refusal { Write-Notices $t }
  Test-That 'a listed component with no text: refused, naming it and where it was looked for, and nothing written' {
    $why -match 'beta: no licence text in .*beta-src' -and $why -notmatch 'alpha:' -and -not (Test-Path $t.Out)
  }

  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit }; stray = @{ 'LICENSE' = $mit } }
  $why = Get-Refusal { Write-Notices $t }
  Test-That 'a fetched component the listing does not have: refused, naming it, and nothing written' {
    $why -match 'stray is on disk at .*stray-src, and third_party/LICENSES\.md does not list it' -and -not (Test-Path $t.Out)
  }

  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
  Remove-Item -LiteralPath (Join-Path $t.Root 'NOTICE')
  Test-That 'the engine''s own notice gone: refused, and nothing written' { (Get-Refusal { Write-Notices $t }) -match 'the engine''s own NOTICE' -and -not (Test-Path $t.Out) }

  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'beta' 'zlib')) @{ alpha = @{ 'LICENSE' = $mit } } @('beta')
  Test-That 'one the build fetched whose sources are gone is not taken for one it never fetched' { (Get-Refusal { Write-Notices $t }) -match 'beta: this build fetched it and its sources are not at' }
  $t = New-Tree @((Row 'alpha' 'MIT (the `LICENSE.txt` file)')) @{ alpha = @{ 'LICENSE' = $mit } }
  Test-That 'a licence file the row names has to be there' { (Get-Refusal { Write-Notices $t }) -match 'alpha: no LICENSE\.txt in' }
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = '' } }
  Test-That 'an empty licence file is not a text' { (Get-Refusal { Write-Notices $t }) -match 'alpha: .*LICENSE is empty' }
  $t = New-Tree @((Row 'alpha' 'MIT plus BSD-3-Clause')) @{ alpha = @{ 'LICENSE' = $mit } }
  Test-That 'each licence that applies needs its own text' { (Get-Refusal { Write-Notices $t }) -match 'alpha: its row says BSD, and no text of it' }
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } } @() @() $portTable
  Set-File (Join-Path $t.Root 'core/x/a.h') $port
  Set-File (Join-Path $t.Root 'core/x/b.h') '// the notice was dropped'
  Test-That 'a ported work whose source lost its notice' { (Get-Refusal { Write-Notices $t }) -match 'a libm: no notice in .*b\.h' }
  # The record's own faults, each named as what it is before anything is written: unnamed, three of
  # them would leave a component out in silence.
  foreach ($fault in @(
      @{ Case = 'a listing with no component in it'; Rows = @(); After = @(); Says = 'LICENSES\.md lists no component' }
      @{ Case = 'a row that does not say where its sources are'; Rows = @((Row 'alpha' 'MIT'), (Row 'beta' 'MIT' 'somewhere')); After = @(); Says = 'beta names neither what it is declared as nor whose checkout' }
      @{ Case = 'a row inside the checkout of one that is not listed'; Rows = @((Row 'alpha' 'MIT'), (Row 'beta' 'MIT' 'none of its own: the ghost row''s checkout')); After = @(); Says = 'beta comes in the checkout of `ghost`, which no row is declared as' }
      @{ Case = 'two works that would share a folder'; Rows = @((Row 'alpha' 'MIT'), (Row 'Alpha' 'MIT' 'none of its own: the alpha row''s checkout')); After = @(); Says = 'would share the folder alpha' }
      @{ Case = 'a ported work whose row names no file'; Rows = @((Row 'alpha' 'MIT')); After = ($portTable[0..3] + '| a libm (its makers) | 1.0 | its notice | sine | nowhere |'); Says = 'a ported work''s row that names no work, or no file' })) {
    $t = New-Tree $fault.Rows @{ alpha = @{ 'LICENSE' = $mit } } @() @() $fault.After
    Test-That $fault.Case { (Get-Refusal { Write-Notices $t }) -match $fault.Says -and -not (Test-Path $t.Out) }
  }
  $t = New-Tree @((Row 'alpha' 'MIT'))
  Test-That 'a build in which no component is found was not read' { (Get-Refusal { Write-Notices $t }) -match 'none of the 1 listed components' }
  Remove-Item -LiteralPath (Join-Path $t.Build 'CMakeCache.txt')
  Test-That 'nor was one with no CMakeCache.txt' { (Get-Refusal { Write-Notices $t }) -match 'which says what the build fetched' }
  Set-File (Join-Path $t.Build 'CMakeCache.txt') 'ENGINE_FETCH_CACHE:PATH=/fetch'
  Test-That 'nor one whose sources came from the shared fetch cache' { (Get-Refusal { Write-Notices $t }) -match 'shared fetch cache' }
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
  Set-File (Join-Path $t.Notices 'LICENSES.md') 'mine'
  Test-That 'notices that are there already are not written over' { (Get-Refusal { Write-Notices $t }) -match 'over nothing' -and (Read-Out $t 'LICENSES.md') -ceq 'mine' }
  Test-That 'nor is the tree itself, whose own files those are' { (Get-Refusal { Write-ThirdPartyNotices -Root $t.Root -BuildDir $t.Build -Destination $t.Root }) -match 'over nothing' -and -not (Test-Path (Join-Path $t.Root 'third_party/licenses')) }
  if ($IsWin) {
    $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
    $held = [IO.File]::Open((Join-Path $t.Build '_deps/alpha-src/LICENSE'), 'Open', 'Read', 'None')
    try { Test-That 'a licence file that cannot be read stops it' { (Get-Refusal { Write-Notices $t }) -ne '' -and -not (Test-Path $t.Out) } } finally { $held.Dispose() }
  }

  # A source that changes between the collecting and the writing: the exporter does them apart.
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
  $collected = Get-ThirdPartyNotices -Root $t.Root -BuildDir $t.Build
  $source = Join-Path $t.Build '_deps/alpha-src/LICENSE'
  Set-File $source ''
  Test-That 'a text emptied after it was collected: what was written is read back, and refused' {
    (Get-Refusal { Write-ThirdPartyNotices -Root $t.Root -Collected $collected -Destination $t.Out }) -match '(?s)were not written whole.*alpha: .*LICENSE is missing or empty'
  }
  Remove-Item -LiteralPath $source
  $part = Join-Path $t.Root 'part'
  Test-That 'one removed after it was collected: refused, and the part that was written has no index' {
    (Get-Refusal { Write-ThirdPartyNotices -Root $t.Root -Collected $collected -Destination $part }) -match 'alpha-src' -and (Test-Path (Join-Path $part 'third_party/LICENSES.md')) -and
    (@(Test-ThirdPartyNotices -Folder $part) -join "`n") -match 'no .*index\.json'
  }

  Write-Host 'a folder already collected'
  $t = New-Tree @((Row 'alpha' 'MIT'), (Row 'off' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
  [void](Write-Notices $t)
  $again = Join-Path $t.Root 'again'
  $r = Copy-ThirdPartyNotices -From $t.Out -Destination $again
  Test-That 'is copied whole' { $r.Files.Count -eq 5 -and [IO.File]::ReadAllText((Join-Path $again 'third_party/licenses/alpha/LICENSE')) -ceq $mit }
  Remove-Item -LiteralPath (Join-Path $again 'third_party/licenses/alpha/LICENSE')
  Test-That 'and refused once a text is gone from it' { (Get-Refusal { Copy-ThirdPartyNotices -From $again -Destination (Join-Path $t.Root 'third') }) -match 'alpha: .*LICENSE is missing or empty' }
  Test-That 'as is a listing with no texts beside it' { (Get-Refusal { Copy-ThirdPartyNotices -From $t.Root -Destination (Join-Path $t.Root 'third') }) -match 'no .*index\.json' }
  # The index against the listing beside it: each edit is one way the two could come apart.
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } } @() @() $portTable
  Set-File (Join-Path $t.Root 'core/x/a.h') $port
  Set-File (Join-Path $t.Root 'core/x/b.h') $port
  [void](Write-Notices $t)
  $indexFile = Join-Path $t.Notices 'licenses/index.json'
  $whole = [IO.File]::ReadAllText($indexFile)
  foreach ($fault in @(
      @{ Case = 'an index without a listed component'; Change = { $edited.components = @($edited.components | Where-Object { $_.component -ne 'alpha' }) }; Says = 'alpha: LICENSES\.md lists it and index\.json does not' }
      @{ Case = 'an index without a ported work'; Change = { $edited.components = @($edited.components | Where-Object { $_.component -ne 'a libm' }) }; Says = 'a libm: LICENSES\.md lists it and index\.json does not' }
      @{ Case = 'a component said to be carried with no file'; Change = { $edited.components[0].files = @() }; Says = 'alpha: said to be carried, with no file' }
      @{ Case = 'a state the format does not have'; Change = { $edited.components[0].state = 'lost' }; Says = 'alpha: index\.json gives it the state ''lost''' }
      @{ Case = 'an index of another version'; Change = { $edited.version = 2 }; Says = 'is not an engine\.third_party\.notices 1' })) {
    $edited = $whole | ConvertFrom-Json
    . $fault.Change
    Set-File $indexFile ($edited | ConvertTo-Json -Depth 8)
    Test-That "$($fault.Case) is not whole" { (@(Test-ThirdPartyNotices -Folder $t.Out) -join "`n") -match $fault.Says }
  }
  Set-File $indexFile $whole
  Test-That 'and as it was written it is' { @(Test-ThirdPartyNotices -Folder $t.Out).Count -eq 0 }
  $listed = Read-Out $t 'LICENSES.md'
  Set-File (Join-Path $t.Notices 'LICENSES.md') $listed.Replace((Row 'alpha' 'MIT'), ((Row 'alpha' 'MIT') + "`n" + (Row 'beta' 'MIT' 'somewhere')))
  Test-That 'a fault of the packaged listing itself is not whole either' { (@(Test-ThirdPartyNotices -Folder $t.Out) -join "`n") -match 'beta names neither what it is declared as nor whose checkout' }

  Write-Host 'the package scripts'
  # A tree with the scripts themselves in it, whose programs are never run: the scripts copy them.
  $t = New-Tree @((Row 'alpha' 'MIT')) @{ alpha = @{ 'LICENSE' = $mit } }
  [void][IO.Directory]::CreateDirectory((Join-Path $t.Root 'tools'))
  foreach ($name in 'package-game.ps1', 'package-tests.ps1', 'export-game-sdk.ps1', 'lib', 'bundle', 'ci') { Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination (Join-Path $t.Root 'tools') -Recurse }
  foreach ($rel in "bin/engine-view$exe", "bin/engine-cli$exe", "bin/engine_x_tests$exe", "bin/game/a_game$dll") { Set-File (Join-Path $t.Build $rel) ('not a program ' * 8) }
  Set-File (Join-Path $t.Root 'content/scene.json') '{}'
  $listing = @{ tests = @(@{ name = 'x'; command = @((Join-Path $t.Build "bin/engine_x_tests$exe")); properties = @() }) } | ConvertTo-Json -Depth 6 -Compress
  Set-File (Join-Path $t.Root 'fake/listing.json') $listing
  Set-File (Join-Path $t.Root 'fake/ctest.ps1') 'Get-Content -LiteralPath (Join-Path $PSScriptRoot "listing.json") -Raw; exit 0'
  function Invoke-Package([string]$root, [string]$script, [string[]]$arguments) {
    $saved = $env:PATH
    $env:PATH = (Join-Path $t.Root 'fake') + [IO.Path]::PathSeparator + $env:PATH
    try { $r = Invoke-TestChild -Script (Join-Path $root "tools/$script") -Arguments $arguments } finally { $env:PATH = $saved }
    # Said: the same on one line, since an error's text is wrapped at the console's width. The colour
    # codes go first: PowerShell writes them to a pipe too, a set at each end of a wrapped line, where they
    # would stand between two words. Its view breaks a message at a space alone and leaves a word longer
    # than the line whole, so a space is what a break is joined with.
    $script:Heard = $r.Out -replace '\x1b\[[0-9;?]*[A-Za-z]', '' -replace '\s+(\|\s+)?', ' '
    return [pscustomobject]@{ Code = $r.Code; Output = $r.Out; Said = $script:Heard }
  }
  # An entry of a zip under its one top folder, or $null; -Names lists them.
  function Read-Zip([string]$zip, [string]$rel) {
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
      foreach ($e in $archive.Entries) {
        if (($e.FullName.Replace('\', '/') -replace '^[^/]+/', '') -cne $rel) { continue }
        $reader = [IO.StreamReader]::new($e.Open())
        try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
      }
      return $null
    } finally { $archive.Dispose() }
  }
  $game = @('-Preset', 'fixture-release', '-Module', 'a_game', '-Scene', (Join-Path $t.Root 'content/scene.json'), '-Out')
  $packages = @(
    @{ Name = 'package-game'; Script = 'package-game.ps1'; Arguments = $game }
    @{ Name = 'package-tests'; Script = 'package-tests.ps1'; Arguments = @('-Preset', 'fixture-release', '-Out') }
  )
  foreach ($p in $packages) {
    $zip = Join-Path $t.Root "$($p.Name).zip"
    $run = Invoke-Package $t.Root $p.Script ($p.Arguments + $zip)
    if ($run.Code -ne 0) { Write-Host $run.Output }
    Test-That "$($p.Name): the zip holds the engine's licence, the listing and the licence text, and its README.txt points at them" {
      $run.Code -eq 0 -and (Read-Zip $zip 'LICENSE') -ceq 'the engine''s licence' -and (Read-Zip $zip 'NOTICE') -ceq 'the engine''s notice' -and
      (Read-Zip $zip 'third_party/LICENSES.md') -match 'alpha' -and (Read-Zip $zip 'third_party/licenses/alpha/LICENSE') -ceq $mit -and
      (Read-Zip $zip 'README.txt') -match 'third_party\\LICENSES\.md'
    }
  }
  Test-That 'the game package lists the notices among its files' { ((Read-Zip (Join-Path $t.Root 'package-game.zip') 'package.json') | ConvertFrom-Json).files.path -contains 'third_party/licenses/alpha/LICENSE' }

  # An SDK in the layout package-game.ps1 knows by sdk.json, with today's scripts and the listing alone.
  $sdk = Join-Path $t.Root 'old-sdk'
  Set-File (Join-Path $sdk 'sdk.json') '{"preset":"fixture-release","commit":"0123456789","dirty":false}'
  Copy-Item -LiteralPath (Join-Path $t.Root 'tools') -Destination $sdk -Recurse
  Copy-Item -LiteralPath (Join-Path $t.Build 'bin') -Destination $sdk -Recurse
  Set-File (Join-Path $sdk 'content/scene.json') '{}'
  Set-File (Join-Path $sdk 'third_party/LICENSES.md') ([IO.File]::ReadAllText((Join-Path $t.Root 'third_party/LICENSES.md')))
  $fromSdk = @('-Module', 'a_game', '-Scene', (Join-Path $sdk 'content/scene.json'), '-Out')
  $zip = Join-Path $t.Root 'sdk.zip'
  $run = Invoke-Package $sdk 'package-game.ps1' ($fromSdk + $zip)
  Test-That 'package-game from an SDK that carries the listing alone: exit 2, no zip' { $run.Code -eq 2 -and $run.Said -match 'index\.json' -and -not (Test-Path $zip) }
  Remove-Item -LiteralPath (Join-Path $sdk 'tools/lib/ThirdPartyNotices.psm1')
  $run = Invoke-Package $sdk 'package-game.ps1' ($fromSdk + $zip)
  Test-That 'nor from one without the module that reads them' { $run.Code -eq 2 -and $run.Said -match 'exported without the third-party notices' -and -not (Test-Path $zip) }

  # The exporter itself over the same tree. A whole export runs engine-view, and these programs are a
  # few bytes, so it is stopped by a scene whose kit has to be generated: after the notices and the
  # binaries are written, and before a program is started, since its engine-content is a folder. What it
  # wrote is then what a package is made from.
  foreach ($rel in "bin/engine-content$exe/none.txt", "bin/engine-host$exe", "bin/game/walk_poc$dll", "bin/schemac$exe", 'shell/index.html') { Set-File (Join-Path $t.Build $rel) ('not a program ' * 8) }
  foreach ($name in 'sdk', 'session-power.ps1') { Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination (Join-Path $t.Root 'tools') -Recurse }
  Set-File (Join-Path $t.Root 'content/kitted.json') '{"ruins":[{"kit":"kit/kit.json"}]}'
  Set-File (Join-Path $t.Root 'content/input-logs/sessions/fly-synthetic.jsonl') '{"columns":[],"map":0,"session":{},"type":"x","version":1}'
  Set-File (Join-Path $t.Root 'apps/engine_view/walk.h') 'k_walk_version = 1;'
  Set-File (Join-Path $t.Root 'foundation/hotload/include/foundation/hotload/module_abi.h') 'k_abi_version = 1;'
  $stopped = "engine-content$([regex]::Escape($exe)) could not be started"
  Set-File (Join-Path $t.Root 'schemas/a.schema') 'x'
  Set-File (Join-Path $t.Root 'core/x/include/core/x/a.h') '#pragma once'
  Set-File (Join-Path $t.Root 'cmake/EngineGameModuleBuild.cmake') '# x'
  $gm = [ordered]@{ GM_CXX = 'cl'; GM_FLAGS = '/W4'; GM_DEFINES = ''; GM_INCLUDES = (Join-Path $t.Root 'core/x/include'); GM_SCHEMAC = (Join-Path $t.Build "bin/schemac$exe"); GM_SCHEMA_ROOT = (Join-Path $t.Root 'schemas'); GM_SUFFIX = $dll }
  Set-File (Join-Path $t.Build 'game_modules/build_config.cmake') (($gm.Keys | ForEach-Object { "set($_ [==[$($gm[$_])]==])" }) -join "`n")
  # Outside the fixture tree, since an export into the tree is refused.
  $sdk = Join-Path $scratch 'exported-sdk'
  $export = @('-Preset', 'fixture-release', '-Out', $sdk, '-Zip', (Join-Path $scratch 'exported-sdk.zip'), '-Scenes', 'content/kitted.json')
  # -Out is there, empty, and the exporter's own working directory: it is written into, never removed.
  [void][IO.Directory]::CreateDirectory($sdk)
  Push-Location -LiteralPath $sdk
  try { $run = Invoke-Package $t.Root 'export-game-sdk.ps1' $export } finally { Pop-Location }
  Test-That 'export-game-sdk writes the notices first, and a folder it did not finish has no sdk.json' {
    $run.Code -eq 2 -and $run.Said -match $stopped -and @(Test-ThirdPartyNotices -Folder $sdk).Count -eq 0 -and -not (Test-Path (Join-Path $sdk 'sdk.json'))
  }
  # What the exporter writes after its scenes: the packing script with whatever it reads, and the file
  # that makes it an SDK. The notices' own modules are left out, since the exporter has to have written them.
  Copy-Item -LiteralPath (Join-Path $t.Root 'tools/package-game.ps1') -Destination (Join-Path $sdk 'tools')
  Copy-Item -LiteralPath (Join-Path $t.Root 'tools/ci') -Destination (Join-Path $sdk 'tools') -Recurse -Force
  foreach ($file in Get-ChildItem -LiteralPath (Join-Path $t.Root 'tools/lib') -File) {
    if ($file.Name -notin 'ThirdPartyNotices.psm1', 'LicenseCheck.psm1') { Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $sdk 'tools/lib') }
  }
  Set-File (Join-Path $sdk 'sdk.json') '{"preset":"fixture-release","commit":"0123456789","dirty":false}'
  Set-File (Join-Path $sdk 'content/scene.json') '{}'
  $zip = Join-Path $t.Root 'exported.zip'
  $run = Invoke-Package $sdk 'package-game.ps1' @('-Module', 'walk_poc', '-Scene', (Join-Path $sdk 'content/scene.json'), '-Out', $zip)
  if ($run.Code -ne 0) { Write-Host $run.Output }
  Test-That 'and package-game finds them there, with the module the exporter carried: the zip holds them' {
    $run.Code -eq 0 -and (Read-Zip $zip 'third_party/licenses/alpha/LICENSE') -ceq $mit -and (Read-Zip $zip 'LICENSE') -ceq 'the engine''s licence'
  }
  # An SDK already at -Out, by the file every reader knows one by and a file no export writes. It is an
  # old export to the exporter once it carries an export's mark (T481), and like any other folder before.
  $old = Join-Path $scratch 'old-sdk'
  $oldJson = Join-Path $old 'sdk.json'
  $stray = Join-Path $old 'bin/old.txt'
  $mark = Join-Path $old '.engine-sdk-export'
  Set-File $oldJson 'the old sdk.json'
  Set-File $stray 'the old file'
  function Test-OldWhole([int]$entries) {
    return @([IO.Directory]::GetFileSystemEntries($old, '*', 'AllDirectories')).Count -eq $entries -and [IO.File]::ReadAllText($oldJson) -ceq 'the old sdk.json' -and [IO.File]::ReadAllText($stray) -ceq 'the old file' -and
      ($entries -eq 3 -or [IO.File]::ReadAllText($mark) -ceq 'the old mark')
  }
  $export[$export.IndexOf($sdk)] = $old
  foreach ($extra in @(), @('-Force')) {
    $run = Invoke-Package $t.Root 'export-game-sdk.ps1' ($export + $extra)
    Test-That "export-game-sdk$(if ($extra) { ' -Force' }) over an SDK with no mark: refused, naming it, and the folder is as it was" {
      $run.Code -eq 2 -and $run.Said.Contains('has no mark of an export') -and ($run.Said -replace ' ', '').Contains(($old -replace ' ', '')) -and (Test-OldWhole 3)
    }
  }
  Set-File $mark 'the old mark'
  $run = Invoke-Package $t.Root 'export-game-sdk.ps1' $export
  Test-That 'over a marked one, without -Force: refused, and the folder is as it was' { $run.Code -eq 2 -and $run.Said -match 'is not empty; -Force replaces it' -and (Test-OldWhole 4) }
  # From a folder below -Out, as a mistyped -Out .. would be: nothing at all is touched, sdk.json neither.
  Push-Location -LiteralPath (Split-Path $stray -Parent)
  try { $run = Invoke-Package $t.Root 'export-game-sdk.ps1' ($export + '-Force') } finally { Pop-Location }
  Test-That 'with -Force from inside it: refused before anything is removed, and the folder is as it was' { $run.Code -eq 2 -and $run.Said -match 'run it from a folder outside' -and (Test-OldWhole 4) }
  $run = Invoke-Package $t.Root 'export-game-sdk.ps1' (@($export | Where-Object { $_ -ne 'content/kitted.json' }) + 'content/none.json' + '-Force')
  Test-That 'with -Force and a scene that is not there: refused before anything is removed, and the folder is as it was' { $run.Code -eq 2 -and $run.Said -match 'no scene content/none\.json' -and (Test-OldWhole 4) }
  # Windows alone refuses to remove a file that is open, as it does for a program running from there.
  if ($IsWin) {
    $held = [IO.File]::Open($stray, 'Open', 'Read', 'None')
    try { $run = Invoke-Package $t.Root 'export-game-sdk.ps1' ($export + '-Force') } finally { $held.Dispose() }
    Test-That 'with -Force and a file of the old SDK held open: it stops, and what is left has no sdk.json and still the mark' {
      $run.Code -ne 0 -and $run.Said -match 'old\.txt' -and (Test-Path $stray) -and -not (Test-Path $oldJson) -and -not (Test-Path (Join-Path $old 'third_party')) -and [IO.File]::ReadAllText($mark) -ceq 'the old mark'
    }
  }
  # On Windows this is the second run over what the first one left, which has to finish the job.
  $run = Invoke-Package $t.Root 'export-game-sdk.ps1' ($export + '-Force')
  Test-That 'with -Force: the old content is gone and the export''s own is there' {
    $run.Code -eq 2 -and $run.Said -match $stopped -and -not (Test-Path $oldJson) -and -not (Test-Path $stray) -and @(Test-ThirdPartyNotices -Folder $old).Count -eq 0 -and
    [IO.File]::ReadAllText($mark) -cne 'the old mark'
  }
  Remove-Item -LiteralPath (Join-Path $t.Build '_deps/alpha-src/LICENSE')
  foreach ($p in $packages) {
    $zip = Join-Path $t.Root "$($p.Name)-refused.zip"
    $run = Invoke-Package $t.Root $p.Script ($p.Arguments + $zip)
    Test-That "$($p.Name): with a licence text gone, exit 2 naming the component, and no zip" { $run.Code -eq 2 -and $run.Said -match 'alpha: no licence text in' -and -not (Test-Path $zip) }
    $zip = Join-Path $t.Root "$($p.Name).zip"
    $before = (Get-FileHash -LiteralPath $zip).Hash
    $run = Invoke-Package $t.Root $p.Script ($p.Arguments + $zip)
    Test-That "$($p.Name): and an earlier run's zip at -Out is left as it was" { $run.Code -eq 2 -and (Get-FileHash -LiteralPath $zip).Hash -eq $before }
  }
  foreach ($case in @(@{ Out = (Join-Path $scratch 'refused-sdk'); Extra = @() }, @{ Out = $sdk; Extra = @('-Force') })) {
    $run = Invoke-Package $t.Root 'export-game-sdk.ps1' (@('-Preset', 'fixture-release', '-Out', $case.Out, '-Zip', (Join-Path $scratch 'refused-sdk.zip'), '-Scenes', 'content/kitted.json') + $case.Extra)
    Test-That "export-game-sdk$(if ($case.Extra) { ' -Force' }): the same, $(if ($case.Extra) { 'and the SDK it would have replaced is whole' } else { 'and no folder' })" {
      $run.Code -eq 2 -and $run.Said -match 'nothing was exported' -and $run.Said -match 'alpha: no licence text in' -and -not (Test-Path (Join-Path $scratch 'refused-sdk.zip')) -and
      $(if ($case.Extra) { (Test-Path (Join-Path $sdk 'sdk.json')) -and @(Test-ThirdPartyNotices -Folder $sdk).Count -eq 0 } else { -not (Test-Path $case.Out) })
    }
  }

  Write-Host 'this tree'
  $plan = Read-NoticePlan -Root $Root
  foreach ($problem in $plan.Problems) { Write-Host "       $problem" }
  Test-That 'every row of its record says where a package finds its text' { $plan.Problems.Count -eq 0 -and $plan.Components.Count -ge 20 }
  Test-That 'every ported source holds a notice a package can carry' {
    $plan.Ported.Count -gt 0 -and @($plan.Ported | ForEach-Object { $_.Paths } | Where-Object { (Get-NoticeComments ([IO.File]::ReadAllText((Join-Path $Root $_)))).Count -eq 0 }).Count -eq 0
  }
  $vendored = @([IO.Directory]::EnumerateDirectories((Join-Path $Root 'third_party')))
  $cacheFile = if ($BuildDir) { Join-Path $BuildDir 'CMakeCache.txt' } else { '' }
  if (-not $cacheFile) {
    Write-Host "  --   the components' own texts were not read: $($vendored.Count) of them are vendored and the rest are in a build's fetched sources (-BuildDir build/<preset>)"
  }
  elseif ((Test-Path -LiteralPath $cacheFile) -and (Select-String -LiteralPath $cacheFile -Pattern '^ENGINE_FETCH_CACHE(:\w+)?=\s*\S' -Quiet)) {
    Write-Host '  --   the components'' own texts were not read: this build took its sources from the shared fetch cache, and no package is made from it'
  }
  else {
    $real = Join-Path $scratch 'this-tree'
    $why = ''
    try { $r = Write-ThirdPartyNotices -Root $Root -BuildDir ([IO.Path]::GetFullPath($BuildDir)) -Destination $real } catch { $why = $_.Exception.Message }
    if ($why) { Write-Host $why } else { Write-Host ("       {0} works, {1} files, {2:N1} MB; not in this build: {3}" -f $r.Carried, $r.Files.Count, ($r.Bytes / 1MB), ($r.NotInBuild -join ', ')) }
    Test-That 'every component this build fetched has its licence text, and the listing has every one' { -not $why }
  }
  Test-That 'no child was lost after the last check above' { $true }
}
finally {
  Remove-Item -Recurse -Force -LiteralPath $scratch -ErrorAction SilentlyContinue
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
