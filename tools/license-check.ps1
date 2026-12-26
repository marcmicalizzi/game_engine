#!/usr/bin/env pwsh
<#
.SYNOPSIS
  The licence check ADR-0014 promised: refuses a dependency whose licence is not on the permissive
  list, or that nobody recorded.

.DESCRIPTION
  tools/license-check.ps1 [-Root <repo>] [-BuildDir <build/<preset>>]

  Reads third_party/LICENSES.md (the record), every FetchContent_Declare under cmake/ and in the
  CMakeLists.txt files (what a configure downloads), and every directory vendored under third_party/,
  and fails naming the dependency when:

  - a row's licence is not one ADR-0014 allows (MIT, BSD, zlib, Apache-2.0, BSL-1.0, public domain;
    LGPL only where the row says the library is dynamically linked; never GPL, AGPL, SSPL, BUSL or
    anything proprietary or source-available);
  - a declaration or a vendored directory has no row, or a row names a declaration that no longer
    exists;
  - with -BuildDir (a configured build tree, whose _deps/<name>-src hold the fetched sources), a
    dependency's own licence file is under a licence its row does not name;
  - an engine source this script lists as a port of a published work ($ported, below: fdlibm's
    transcendentals and arctangent) has no row in the record's "Ported, not vendored" table, a row
    there names a file the list does not hold, or the file no longer carries its work's notice
    (roadmap T86);
  - a routine tagged `// engine-credit: <work>` has no row for that work, file and routine in the
    record's "Routines that follow a source", a row there names a file or a routine the tree no
    longer has or a file with no tag, or a work whose licence asks that its notice be kept has none
    under "The notices" (roadmap T456). A routine that follows a source and carries no tag is not
    found: docs/ci/licences.md says what that leaves to a reader. A row marked **to be rewritten (R7)**
    is held to its tags like any other and named in the last line of a clean run; it is not a failure;
  - a routine marked `// engine-rewrite: <roadmap row> <reason>` names a row docs/roadmap.md does not
    have, or has in any state but open, in progress or blocked (a done row's routine should be gone,
    and a deferred row is a stay, the owner's to grant), or has no line in
    tools/rewrite-exemptions.txt; a line there gives no reason, or its routine is marked no longer; or
    a routine of a work marked in the record is not marked.

  It judges and never edits, opens no source and fetches nothing; a file it cannot read stops it.

  The rules are tools/lib/LicenseCheck.psm1's, tested by tools/license-check.Tests.ps1. It runs in
  `tools/dev.ps1 lint`, as the CTest test `lint.licenses` in every preset (with that preset's build
  tree, so CI reads the fetched licence files too), and in CI's documentation job, which has no
  build and checks the record and the declarations alone.

  Exit codes: 0 clean; 1 a problem, each printed with the file and line to fix.
#>
[CmdletBinding()]
param(
  [string]$Root = '',
  [string]$BuildDir = ''
)
$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path }
Import-Module (Join-Path $PSScriptRoot 'lib/LicenseCheck.psm1') -Force

$sources = @{}
if ($BuildDir) {
  $deps = Join-Path $BuildDir '_deps'
  foreach ($d in (Find-FetchContentDeclarations -Root $Root)) {
    $src = Join-Path $deps ("$($d.Name)-src".ToLowerInvariant())
    if (Test-Path -LiteralPath $src) { $sources[$d.Name] = $src }
  }
}
$result = Invoke-LicenseCheck -Root $Root -SourceDirs $sources
# **The engine sources that are ports of a published work** (roadmap T86): each is held against
# third_party/LICENSES.md's "Ported, not vendored" table both ways, and must carry the line of its
# work's notice given here. A new port adds its line here and its row there in the same commit.
$ported = @(
  @{ Path = 'core/math/include/core/math/deterministic.h'; Notice = 'Permission to use, copy, modify, and distribute this' }
  @{ Path = 'domain/flora/src/sward.cpp'; Notice = 'Permission to use, copy, modify, and distribute this' }
)
$portProblems = @(Test-PortedSources -Root $Root -Ported $ported)
# **Files the record credits that carry no tag** (roadmap T456): frozen references, whose own rule is
# that they are never edited. The check refuses an entry that is no longer needed.
$pageOnly = @(
  'domain/gfx/tests/ground_detail_reference_v1.h'
  'domain/gfx/tests/ground_detail_reference_v2.h'
)
$followed = Test-FollowedSources -Root $Root -PageOnly $pageOnly
$works = @($followed.Rows).Count
$tags = @($followed.Credits).Count
$rows = @($result.Rows).Count
$decls = @($result.Declarations).Count
$problems = @($result.Problems) + $portProblems + @($followed.Problems) + @(Test-RewriteMarks -Root $Root -Followed $followed)
foreach ($n in $result.Notes) { Write-Host "license-check: note: $n" }
if ($problems.Count -gt 0) {
  foreach ($p in $problems) { Write-Host "license-check: $p" -ForegroundColor Red }
  Write-Host "license-check: $($problems.Count) problem(s) over $rows recorded dependencies, $decls declarations, $($ported.Count) ported sources and $tags credits to $works followed works" -ForegroundColor Red
  exit 1
}
$read = $sources.Count
Write-Host "license-check: $rows recorded dependencies, $decls declarations, $read dependencies' licence files read: every licence on ADR-0014's list; $($ported.Count) ported sources, each recorded and carrying its notice; $(Get-FollowedSummary -Followed $followed); every rewrite mark's row open, in progress or blocked; $(Get-RewriteSummary -Followed $followed)"
exit 0
