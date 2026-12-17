#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/docs-check.ps1. Runs under CTest as `tools.docs_check`.

.DESCRIPTION
  Builds a small documented tree in a temporary directory — two modules, an app, two ADRs, a
  plan page, an experiment write-up, a phase ledger, a root README with a layout table and a dated
  line — checks that it passes, and then breaks it one way at a time: a module with no page, a
  page with no module, a link to nothing, an anchor that is not a heading, a status the template
  does not allow, an ADR nobody indexed, a module the README's table leaves out, a dated line
  older than the ledger's newest note, a proposed ADR a done row cites with no acceptance row.
  Each case asserts the
  message *and* that the run failed, because a check that reports a problem and exits 0 is worse
  than no check at all.

  Every case gets its own copy of the fixture, so a case cannot pass because of what another one
  left behind.

      pwsh tools/docs-check.Tests.ps1 [-KeepTemp]
#>
[CmdletBinding()]
param([switch]$KeepTemp)

$ErrorActionPreference = 'Stop'

$check = Join-Path $PSScriptRoot 'docs-check.ps1'
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
$roots = New-Object System.Collections.Generic.List[string]

function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { $ok = $false }
  if ($ok) {
    Write-Host "  ok   $what"
  } else {
    Write-Host "  FAIL $what" -ForegroundColor Red
    $failures.Add($what)
  }
}

function Invoke-Check([string]$root) {
  # The report is written with Write-Host, which is the information stream, not output: *>&1
  # brings every stream back so the tests can read what a contributor would see.
  $out = (& $check -Root $root *>&1 | Out-String)
  return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $out }
}

# The check failed, and it said this about it. The expected text is a literal, because the
# message is the product: an agent reading it has to know which file to open.
function Test-Reports([string]$what, [string]$root, [string]$expected) {
  $script:checks++
  $result = Invoke-Check $root
  if ($result.Code -eq 1 -and $result.Out.Contains($expected)) {
    Write-Host "  ok   $what"
  } else {
    Write-Host "  FAIL $what (exit $($result.Code), expected to see: $expected)" -ForegroundColor Red
    Write-Host ($result.Out -split "`n" | ForEach-Object { "       $_" }) -Separator "`n"
    $failures.Add($what)
  }
}

function Test-Passes([string]$what, [string]$root) {
  $script:checks++
  $result = Invoke-Check $root
  if ($result.Code -eq 0) {
    Write-Host "  ok   $what"
  } else {
    Write-Host "  FAIL $what (exit $($result.Code))" -ForegroundColor Red
    Write-Host ($result.Out -split "`n" | ForEach-Object { "       $_" }) -Separator "`n"
    $failures.Add($what)
  }
}

function Set-FixtureFile([string]$root, [string]$rel, [string]$text) {
  $path = Join-Path $root $rel
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
  $text = $text -replace "`r`n", "`n"
  if (-not $text.EndsWith("`n")) { $text += "`n" }
  [System.IO.File]::WriteAllText($path, $text, (New-Object System.Text.UTF8Encoding $false))
}

function Add-FixtureLine([string]$root, [string]$rel, [string]$text) {
  $path = Join-Path $root $rel
  $existing = (Get-Content -LiteralPath $path -Raw) -replace "`r`n", "`n"
  Set-FixtureFile $root $rel ($existing + $text)
}

# A tree that passes: two modules with pages and rows, an app named on the apps page and in its
# row, two indexed ADRs, a plan page in the plan's index, an experiment with its write-up.
function New-Fixture {
  $root = Join-Path ([IO.Path]::GetTempPath()) "engine-docs-check-$([guid]::NewGuid().ToString('N'))"
  $roots.Add($root)

  Set-FixtureFile $root 'CMakeLists.txt' "project(Fixture)`nadd_subdirectory(core)`nadd_subdirectory(apps)`n"
  Set-FixtureFile $root 'core/CMakeLists.txt' "add_subdirectory(base)`nadd_subdirectory(containers)`n"
  Set-FixtureFile $root 'core/base/CMakeLists.txt' "engine_module(NAME base LAYER core)`n"
  Set-FixtureFile $root 'core/containers/CMakeLists.txt' "engine_module(NAME containers LAYER core`n  DEPS base`n  SOURCES src/containers.cpp)`n"
  Set-FixtureFile $root 'apps/CMakeLists.txt' "add_subdirectory(engine_cli)`n"
  Set-FixtureFile $root 'apps/engine_cli/CMakeLists.txt' "engine_app(NAME engine_cli OUTPUT engine-cli SOURCES main.cpp DEPS base)`n"

  Set-FixtureFile $root 'docs/subsystems/README.md' @'
# Subsystem pages

| Module | Layer | Page |
|---|---|---|
| base | core | [base.md](base.md) |
| containers | core | [containers.md](containers.md) |
| engine_cli | apps | [apps.md](apps.md) |
'@
  Set-FixtureFile $root 'docs/subsystems/base.md' "# base (core)`n`n**Purpose.** The bottom of the tree.`n"
  Set-FixtureFile $root 'docs/subsystems/containers.md' "# containers (core)`n`n**Purpose.** The engine container set.`n"
  Set-FixtureFile $root 'docs/subsystems/apps.md' "# apps: engine-cli (apps)`n`n**Purpose.** ``engine-cli`` is the scriptable client.`n"

  Set-FixtureFile $root 'docs/adr/0000-template.md' @'
# ADR-NNNN: <short title>

- **Status:** Proposed | Accepted | Superseded by ADR-MMMM
- **Date:** YYYY-MM-DD
- **Plan references:** docs/plan/<file> §<section>

## Context

What forced a decision.
'@
  Set-FixtureFile $root 'docs/adr/0001-first-decision.md' @'
# ADR-0001: The first decision

- **Status:** Accepted
- **Date:** 2026-01-01

## Context

Something had to be decided.
'@
  Set-FixtureFile $root 'docs/adr/0002-second-decision.md' @'
# ADR-0002: The second decision

- **Status:** Accepted
- **Date:** 2026-01-02

## Context

So did something else.
'@
  Set-FixtureFile $root 'docs/adr/README.md' @'
# Architecture Decision Records

Numbered and immutable once accepted. Use [0000-template.md](0000-template.md).

| ADR | Title | Status |
|---|---|---|
| [0001](0001-first-decision.md) | The first decision | Accepted |
| [0002](0002-second-decision.md) | The second decision | Accepted |
'@

  Set-FixtureFile $root 'docs/plan/README.md' @'
# Plan

| Document | Covers |
|---|---|
| [01-shape](01-shape.md) | the shape of the thing |
| [10-roadmap-risks](10-roadmap-risks.md) | the phase ledger |

Experiment write-ups live in [docs/experiments](../experiments/).
'@
  Set-FixtureFile $root 'docs/plan/10-roadmap-risks.md' $fixtureLedger
  Set-FixtureFile $root 'docs/experiments/notes-2026-02-02.md' "# Notes`n`nA write-up whose name carries a date.`n"
  Set-FixtureFile $root 'docs/plan/01-shape.md' @'
# 01 — The shape

## 1.1 A section

The first decision is [ADR-0001](../adr/0001-first-decision.md#context), the shape is
[§1.1](#11-a-section), and `base` has [a page](../subsystems/base.md#base-core).

| ID | Question | Method | Decides |
|---|---|---|---|
| E1 | Does it work? | Measure it | Everything. **Done 2026-01-02** ([results](../experiments/e1-thing.md)) |
'@
  Set-FixtureFile $root 'docs/experiments/e1-thing.md' "# E1 — Does it work?`n`nIt does.`n"

  Set-FixtureFile $root 'AGENTS.md' "# Working in this repository`n`nRead the plan first.`n"
  Set-FixtureFile $root 'docs/experiments/README.md' "# Experiments`n`nOne write-up per experiment.`n"
  Set-FixtureFile $root 'docs/roadmap.md' $fixtureRoadmap
  Set-FixtureFile $root 'README.md' $fixtureReadme
  return $root
}

# The fixture's root README: a dated line on line 3, then a layout table whose core/ row is line 9
# (a module list with prose beside a name) and whose apps/ row names an app and a path, neither of
# them a module.
$fixtureReadme = @'
# Fixture engine

Status lives in the plan's ledger; in one line as of 2026-01-05, the fixture builds.
Layers: `core/` holds the bottom of the tree and `apps/` the executables; `engine-cli` is the
scriptable client.

| Directory | Layer | Holds |
|---|---|---|
| `core/` | L0 | `base` (the bottom of the tree), `containers` |
| `apps/` | L4 | `engine_cli`, built as `engine-cli`, from `apps/engine_cli` |

- [docs/plan/README.md](docs/plan/README.md)
- [docs/adr/README.md](docs/adr/README.md)
- [docs/subsystems/README.md](docs/subsystems/README.md)
- [docs/experiments/README.md](docs/experiments/README.md)
- [docs/roadmap.md](docs/roadmap.md)
- [AGENTS.md](AGENTS.md)
'@

# The fixture's phase ledger: its newest dated note, 2026-01-05, is on line 13. A later date before
# §10.8 and after it, and one in a link's target inside it, are not the ledger's notes.
$fixtureLedger = @'
# 10 — Roadmap and risks

## 10.2 Phases

Phase 2 is planned for 2026-02-01, which is a plan and not a note of the ledger.

## 10.8 Calibrating the estimates

| Phase | Actual |
|---|---|
| 0 Foundations | closed 2026-01-03 |

**Not rescaled yet** (2026-01-05; the [notes](../experiments/notes-2026-02-02.md) carry a date in a name).

## 10.9 After the ledger

Revisit on 2026-03-01.
'@

function Set-FixtureReadme([string]$root, [string]$old, [string]$new) {
  if (-not $fixtureReadme.Contains($old)) { throw "the fixture README has no '$old' to replace" }
  Set-FixtureFile $root 'README.md' ($fixtureReadme.Replace($old, $new))
}

# The fixture's roadmap: a legend table the check must leave alone, then two item tables whose
# rows exercise each state that carries a rule (done with an ADR, a date and a commit; blocked
# by something; open with dependencies across tables). Line 13 is R1, line 21 is T2.
$fixtureRoadmap = @'
# Roadmap

A change that finishes, starts or blocks an item updates its row in the same commit.

| State | Means |
|---|---|
| done | finished, and the row names what closed it |

## R — The renderer

| # | Item | State | Depends on | Effort | Reasoning | Where |
|---|---|---|---|---|---|---|
| R1 | The first decision | done (ADR-0001) | | S | design | [ADR-0001](adr/0001-first-decision.md) |
| R2 | The shape | open | R1 | M | routine | [01 §1.1](plan/01-shape.md#11-a-section) |

## T — Tools

| # | Item | State | Depends on | Effort | Reasoning | Where |
|---|---|---|---|---|---|---|
| T1 | Does it work | done (2026-01-02, 2ce98b21) | R1, R2 | L | research | [E1](experiments/e1-thing.md) |
| T2 | A runner | blocked (a machine with a GPU) | T1 | S | routine | [base](subsystems/base.md) |
'@

function Set-FixtureRoadmap([string]$root, [string]$old, [string]$new) {
  if (-not $fixtureRoadmap.Contains($old)) { throw "the fixture roadmap has no '$old' to replace" }
  Set-FixtureFile $root 'docs/roadmap.md' ($fixtureRoadmap.Replace($old, $new))
}

try {
  Write-Host 'case: a tree that follows the rule'
  $root = New-Fixture
  Test-Passes 'the fixture passes as built' $root
  Test-That 'the report counts what it read' { (Invoke-Check $root).Out -match 'docs-check: OK \(\d+ markdown files' }

  Write-Host 'case: a module with no page'
  $root = New-Fixture
  Set-FixtureFile $root 'core/math/CMakeLists.txt' "engine_module(NAME math LAYER core DEPS base)`n"
  Test-Reports 'names the manifest that declared it' $root `
    "core/math/CMakeLists.txt:1: [subsystems] module 'math' has no docs/subsystems/math.md"

  Write-Host 'case: a page that is in no index'
  $root = New-Fixture
  Set-FixtureFile $root 'core/math/CMakeLists.txt' "engine_module(NAME math LAYER core DEPS base)`n"
  Set-FixtureFile $root 'docs/subsystems/math.md' "# math (core)`n`n**Purpose.** Vectors.`n"
  Test-Reports 'an unlisted page is a failure' $root 'docs/subsystems/math.md is not listed in the table'

  Write-Host 'case: a row whose layer is not where the module lives'
  $root = New-Fixture
  Set-FixtureFile $root 'foundation/io/CMakeLists.txt' "engine_module(NAME io LAYER foundation DEPS base)`n"
  Set-FixtureFile $root 'docs/subsystems/io.md' "# io (foundation)`n`n**Purpose.** Files.`n"
  Add-FixtureLine $root 'docs/subsystems/README.md' "| io | core | [io.md](io.md) |`n"
  Test-Reports 'the layer has to match the directory' $root `
    "module 'io' lives in foundation/ but the table says the core layer"

  Write-Host 'case: a stale page'
  $root = New-Fixture
  Set-FixtureFile $root 'docs/subsystems/ghost.md' "# ghost (core)`n`n**Purpose.** A module that was deleted.`n"
  Add-FixtureLine $root 'docs/subsystems/README.md' "| ghost | core | [ghost.md](ghost.md) |`n"
  Test-Reports 'a page for a module that does not exist' $root `
    "docs/subsystems/ghost.md:1: [subsystems] no module 'ghost' is declared"

  Write-Host 'case: an app nobody documented'
  $root = New-Fixture
  Set-FixtureFile $root 'apps/engine_view/CMakeLists.txt' "engine_app(NAME engine_view OUTPUT engine-view SOURCES main.cpp DEPS base)`n"
  Test-Reports 'the apps page must name it' $root "app 'engine_view' is not mentioned in docs/subsystems/apps.md"
  Set-FixtureFile $root 'docs/subsystems/apps.md' "# apps: engine-cli, engine-view (apps)`n`n**Purpose.** ``engine-cli`` and ``engine-view``.`n"
  Test-Reports 'and so must its row' $root "app 'engine_view' is missing from the apps row of the table"

  Write-Host 'case: a link to nothing'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' "`nSee [the missing decision](../adr/0009-missing.md).`n"
  Test-Reports 'the link and the line that holds it' $root "docs/plan/01-shape.md:12: [link] '../adr/0009-missing.md' does not exist"

  Write-Host 'case: an anchor that is not a heading'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' "`nSee [the wrong section](../adr/0001-first-decision.md#decision).`n"
  Test-Reports 'names the file the anchor was looked for in' $root `
    "[link] '#decision' is not a heading in docs/adr/0001-first-decision.md"

  Write-Host 'case: anchors follow GitHub s slug rules'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/subsystems/base.md' "`n## Notes`n`nfirst`n`n## Notes`n`nsecond`n`n## 2.5 Repository layout: the rules`n"
  Add-FixtureLine $root 'docs/plan/01-shape.md' @'

[first](../subsystems/base.md#notes), [second](../subsystems/base.md#notes-1),
[punctuation dropped](../subsystems/base.md#25-repository-layout-the-rules).
'@
  Test-Passes 'duplicate headings, punctuation, and numbers resolve' $root
  Add-FixtureLine $root 'docs/plan/01-shape.md' "`n[a third one](../subsystems/base.md#notes-2).`n"
  Test-Reports 'and a third duplicate does not exist' $root "'#notes-2' is not a heading"

  Write-Host 'case: the escape comment'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' @'

<!-- docs-check: ignore-link the manifest only exists after a configure -->
The build writes [a manifest](../../build/msvc-debug/shaders/manifest.json).
'@
  Test-Passes 'a link with a reason on the line before is allowed' $root
  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' @'

<!-- docs-check: ignore-link -->
The build writes [a manifest](../../build/msvc-debug/shaders/manifest.json).
'@
  Test-Reports 'an escape without a reason is not' $root 'ignore-link escape needs a reason'

  Write-Host 'case: links inside code fences are examples, not links'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' "`n" + '```markdown' + "`n[a template link](nowhere.md)`n" + '```' + "`n"
  Test-Passes 'a fenced example is not checked' $root

  Write-Host 'case: ADR status'
  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/0002-second-decision.md' "# ADR-0002: The second decision`n`n- **Status:** Probably`n- **Date:** 2026-01-02`n"
  Test-Reports 'a status the template does not allow' $root "'Probably' is not one of: Proposed | Accepted | Superseded by ADR-MMMM"

  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/0002-second-decision.md' "# ADR-0002: The second decision`n`n- **Status:** Superseded by ADR-0009`n- **Date:** 2026-01-02`n"
  Test-Reports 'superseded by an ADR that does not exist' $root "names ADR-0009, which does not exist"

  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/0002-second-decision.md' "# ADR-0002: The second decision`n`n- **Date:** 2026-01-02`n`n## Context`n`nNo status at all.`n"
  Test-Reports 'no status line' $root "no '**Status:**' line"

  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/0002-second-decision.md' "# ADR-0002: The second decision`n`n- **Status:** Superseded by ADR-0001`n- **Date:** 2026-01-02`n"
  Set-FixtureFile $root 'docs/adr/README.md' @'
# Architecture Decision Records

Use [0000-template.md](0000-template.md).

| ADR | Title | Status |
|---|---|---|
| [0001](0001-first-decision.md) | The first decision | Accepted |
| [0002](0002-second-decision.md) | The second decision | Superseded by ADR-0001 |
'@
  Test-Passes 'superseded by an ADR that does exist' $root

  Write-Host 'case: the ADR index'
  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/0003-third-decision.md' "# ADR-0003: The third decision`n`n- **Status:** Proposed`n- **Date:** 2026-01-03`n"
  Test-Reports 'an ADR nobody indexed' $root '0003-third-decision.md is not listed in the index'

  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/0004-fourth-decision.md' "# ADR-0004: The fourth decision`n`n- **Status:** Proposed`n- **Date:** 2026-01-04`n"
  Add-FixtureLine $root 'docs/adr/README.md' "| [0004](0004-fourth-decision.md) | The fourth decision | Proposed |`n"
  Test-Reports 'a gap in the numbers' $root 'no ADR-0003, but ADR-0004 exists'

  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/README.md' @'
# Architecture Decision Records

Use [0000-template.md](0000-template.md).

| ADR | Title | Status |
|---|---|---|
| [0001](0001-first-decision.md) | The first decision | Accepted |
| [0002](0002-second-decision.md) | A different title entirely | Proposed |
'@
  Test-Reports 'a title the index invented' $root "the title differs from the ADR's own"
  Test-Reports 'a status the index is behind on' $root "the status differs from the ADR's own"

  $root = New-Fixture
  Set-FixtureFile $root 'docs/adr/README.md' @'
# Architecture Decision Records

Use [0000-template.md](0000-template.md).

| ADR | Title | Status |
|---|---|---|
| [0001](0001-first-decision.md) | The first decision | Accepted |
| [0002](0002-second-decision.md) | The second decision (revisited after E1) | Accepted |
'@
  Test-Passes 'the index may add a note after the title' $root

  Write-Host 'case: references to ADRs and experiments'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/subsystems/base.md' "`nThis follows ADR-0042.`n"
  Test-Reports 'an ADR number nobody wrote' $root 'ADR-0042 is referenced but docs/adr/0042-*.md does not exist'

  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' "| E2 | Does that work? | Measure it | Everything. **Done 2026-01-03** |`n"
  Test-Reports 'a finished experiment with no write-up' $root 'reports a result but links no write-up'

  $root = New-Fixture
  Add-FixtureLine $root 'docs/plan/01-shape.md' "| E3 | Will it work? | It is measured by a harness | Not yet run |`n"
  Test-Passes 'prose about measuring is not a result' $root

  Write-Host 'case: the plan index'
  $root = New-Fixture
  Set-FixtureFile $root 'docs/plan/02-scope.md' "# 02 — Scope`n`nIn scope: this.`n"
  Test-Reports 'a plan page the plan does not list' $root "docs/plan/02-scope.md is not listed in the plan's document table"

  Write-Host 'case: the root README'
  $root = New-Fixture
  Set-FixtureFile $root 'README.md' @'
# Fixture engine

Layers: `core/` and `apps/`. See [docs/plan/README.md](docs/plan/README.md), [docs/adr/README.md](docs/adr/README.md),
[docs/subsystems/README.md](docs/subsystems/README.md), [docs/experiments/README.md](docs/experiments/README.md) and [AGENTS.md](AGENTS.md).
'@
  Test-Reports 'a root README that names no executable is reported' $root `
    "README.md:1: [readme] the root README does not name the executable 'engine_cli'"
  $root = New-Fixture
  Set-FixtureFile $root 'README.md' @'
# Fixture engine

Layers: `core/` and `apps/`; `engine-cli` is the client. See [docs/plan/README.md](docs/plan/README.md),
[docs/subsystems/README.md](docs/subsystems/README.md), [docs/experiments/README.md](docs/experiments/README.md) and [AGENTS.md](AGENTS.md).
'@
  Test-Reports 'a root README that drops an index link is reported' $root `
    'README.md:1: [readme] the root README does not link docs/adr/README.md'
  $root = New-Fixture
  Remove-Item -LiteralPath (Join-Path $root 'README.md')
  Test-Reports 'a repository with no root README is reported' $root `
    'README.md:1: [readme] the repository has no README.md at its root'

  # Roadmap T251: the layout table names every declared module in its directory's row and nothing
  # that is gone. Each break below leaves the subsystem index whole, so the README is all it fails.
  Write-Host "case: the root README's layout table"
  $root = New-Fixture
  Set-FixtureFile $root 'core/math/CMakeLists.txt' "engine_module(NAME math LAYER core DEPS base)`n"
  Set-FixtureFile $root 'docs/subsystems/math.md' "# math (core)`n`n**Purpose.** Vectors.`n"
  Add-FixtureLine $root 'docs/subsystems/README.md' "| math | core | [math.md](math.md) |`n"
  Test-Reports 'a declared module the table leaves out is named, with its row' $root `
    "README.md:9: [readme] module 'math' (declared in core/math/CMakeLists.txt) is not named in the root README's layout row for core/"
  Set-FixtureReadme $root '`containers` |' '`containers`, `math` |'
  Test-Passes 'and named in its row, it passes' $root

  $root = New-Fixture
  Set-FixtureReadme $root '`containers` |' '`containers`, `ghost` |'
  Test-Reports 'a name in the table that no declaration has is named' $root `
    "README.md:9: [readme] the root README's layout row for core/ names 'ghost', which no engine_module() declares"

  $root = New-Fixture
  Set-FixtureFile $root 'foundation/io/CMakeLists.txt' "engine_module(NAME io LAYER foundation DEPS base)`n"
  Set-FixtureFile $root 'docs/subsystems/io.md' "# io (foundation)`n`n**Purpose.** Files.`n"
  Add-FixtureLine $root 'docs/subsystems/README.md' "| io | foundation | [io.md](io.md) |`n"
  Set-FixtureReadme $root "| ``apps/`` |" "| ``foundation/`` | L1 | the files |`n| ``apps/`` |"
  Test-Reports 'a module of another layer left out of its own row' $root `
    "README.md:10: [readme] module 'io' (declared in foundation/io/CMakeLists.txt) is not named in the root README's layout row for foundation/"
  # The same tree, its foundation/ row kept, with io moved to the core/ row.
  Set-FixtureFile $root 'README.md' ($fixtureReadme.Replace("| ``apps/`` |", "| ``foundation/`` | L1 | the files |`n| ``apps/`` |").Replace('`containers` |', '`containers`, `io` |'))
  Test-Reports 'a module in the wrong layer''s row is named, with both rows' $root `
    "README.md:9: [readme] module 'io' lives in foundation/ but the root README's layout table names it in the row for core/"
  $result = Invoke-Check $root
  Test-That 'and it is that tree''s one problem, not also reported as missing' { $result.Out -match 'docs-check: 1 problem\(s\)' }

  $root = New-Fixture
  Set-FixtureReadme $root "| ``core/`` | L0 | ``base`` (the bottom of the tree), ``containers`` |`n" ''
  Test-Reports 'a module whose directory has no row at all' $root `
    "README.md:9: [readme] module 'base' (declared in core/base/CMakeLists.txt) is not named in the root README's layout table, which has no row for core/"

  $root = New-Fixture
  # Written directly: Set-FixtureFile makes every file LF.
  [IO.File]::WriteAllText((Join-Path $root 'README.md'), ($fixtureReadme -replace "`r`n", "`n" -replace "`n", "`r`n"))
  Test-Passes 'a README with CRLF line endings reads the same' $root

  Write-Host "case: the root README's dated line"
  $root = New-Fixture
  Set-FixtureReadme $root 'as of 2026-01-05' 'as of 2026-01-04'
  Test-Reports 'a dated line older than the ledger names both dates' $root `
    "README.md:3: [readme] the root README's dated line is as of 2026-01-04, older than the phase ledger's newest dated note, 2026-01-05 (docs/plan/10-roadmap-risks.md:13)"
  $root = New-Fixture
  Set-FixtureReadme $root 'in one line as of 2026-01-05, the fixture builds' 'the fixture builds'
  Test-Reports 'a README with no dated line' $root `
    "README.md:1: [readme] the root README has no dated line ('as of YYYY-MM-DD'); the phase ledger's newest dated note is 2026-01-05"
  $root = New-Fixture
  Set-FixtureFile $root 'docs/plan/10-roadmap-risks.md' ($fixtureLedger.Replace('## 10.8 Calibrating', '## Calibrating'))
  Test-Reports 'a ledger whose 10.8 has gone' $root `
    "docs/plan/10-roadmap-risks.md:1: [readme] the phase ledger has no '## 10.8' section"
  $root = New-Fixture
  Set-FixtureFile $root 'docs/plan/10-roadmap-risks.md' ($fixtureLedger.Replace('## 10.8 Calibrating the estimates', '## 10.10 Calibrating the estimates'))
  Test-Reports 'a ledger whose 10.8 was renumbered fails too, never passes by finding nothing' $root `
    "docs/plan/10-roadmap-risks.md:1: [readme] the phase ledger has no '## 10.8' section"
  # A bare "## 10.8", nothing after the number, is still the ledger: an older line still fails.
  $root = New-Fixture
  Set-FixtureFile $root 'docs/plan/10-roadmap-risks.md' ($fixtureLedger.Replace('## 10.8 Calibrating the estimates', '## 10.8'))
  Set-FixtureReadme $root 'as of 2026-01-05' 'as of 2026-01-04'
  Test-Reports 'a bare 10.8 heading is read' $root `
    "the root README's dated line is as of 2026-01-04, older than the phase ledger's newest dated note, 2026-01-05 (docs/plan/10-roadmap-risks.md:13)"
  $root = New-Fixture
  Remove-Item -LiteralPath (Join-Path $root 'docs/plan/10-roadmap-risks.md')
  Set-FixtureFile $root 'docs/plan/README.md' ((Get-Content -LiteralPath (Join-Path $root 'docs/plan/README.md') -Raw).Replace("| [10-roadmap-risks](10-roadmap-risks.md) | the phase ledger |`n", ''))
  Set-FixtureReadme $root 'in one line as of 2026-01-05, the fixture builds' 'the fixture builds'
  Test-Passes 'a tree with no ledger owes no dated line' $root

  Write-Host 'case: the roadmap'
  $root = New-Fixture
  Add-FixtureLine $root 'docs/roadmap.md' "| R2 | The shape again | open | | S | routine | [01](plan/01-shape.md) |`n"
  Test-Reports 'an id used twice, at the second row' $root `
    'docs/roadmap.md:22: [roadmap] R2 is used twice (first on line 14)'

  $root = New-Fixture
  Set-FixtureRoadmap $root '| open | R1 |' '| open | R1, R9 |'
  Test-Reports 'a dependency that is no row' $root "R2 depends on R9, which is no row's id"
  $root = New-Fixture
  Set-FixtureRoadmap $root '| open | R1 |' '| open | the shape |'
  Test-Reports 'a dependency that is not an id' $root "R2 depends on 'the', which is not an item id"
  $root = New-Fixture
  Set-FixtureRoadmap $root '| open | R1 |' '| open | — |'
  Test-Passes 'a dash means no dependency' $root

  $root = New-Fixture
  Set-FixtureRoadmap $root 'done (ADR-0001)' 'done'
  Test-Reports 'a done row that names nothing' $root `
    'docs/roadmap.md:13: [roadmap] R1 is done but does not say what closed it'
  $root = New-Fixture
  Set-FixtureRoadmap $root 'done (ADR-0001)' 'done (defaced)'
  Test-Reports 'a word spelled in hex is not a commit' $root 'R1 is done but does not say what closed it'
  $root = New-Fixture
  Set-FixtureRoadmap $root 'done (ADR-0001)' 'done (d1a2e690)'
  Test-Passes 'a commit closes a row' $root

  $root = New-Fixture
  Set-FixtureRoadmap $root 'blocked (a machine with a GPU)' 'blocked'
  Test-Reports 'a blocked row that says nothing of what by' $root 'T2 is blocked but does not say by what'
  $root = New-Fixture
  Set-FixtureRoadmap $root '| open | R1 |' '| finished | R1 |'
  Test-Reports 'a state outside the vocabulary' $root "R2's state 'finished' is not one of: done, in progress, open, blocked, deferred"
  $root = New-Fixture
  Set-FixtureRoadmap $root '| R1, R2 | L | research |' '| R1, R2 | XL | hard |'
  Test-Reports 'an effort outside the vocabulary' $root "T1's effort 'XL' is not one of: S, M, L"
  Test-Reports 'a reasoning outside the vocabulary' $root "T1's reasoning 'hard' is not one of: routine, design, research"

  $root = New-Fixture
  Set-FixtureRoadmap $root '[base](subsystems/base.md)' 'the base page'
  Test-Reports 'a row with no Where link' $root 'T2 has no Where link'
  $root = New-Fixture
  Set-FixtureRoadmap $root '[base](subsystems/base.md)' '[base](subsystems/nothing.md)'
  Test-Reports 'a Where link to nothing' $root "docs/roadmap.md:21: [link] 'subsystems/nothing.md' does not exist"

  $root = New-Fixture
  Set-FixtureRoadmap $root '| R1 | The first' '| R-1 | The first'
  Test-Reports 'an id that is not an area letter and a number' $root "'R-1' is not an item id"
  $root = New-Fixture
  Set-FixtureRoadmap $root "## T — Tools`n`n| # | Item | State | Depends on |" "## T — Tools`n`n| # | Item | State | Needs |"
  Test-Reports 'an item table without a column the rules read' $root `
    "docs/roadmap.md:18: [roadmap] this item table has no 'Depends on' column"
  # A blank line inside an item table makes the rows after it a table of their own, with no '#'
  # header, which no rule read (T115: forty rows of the real roadmap went unchecked so).
  $root = New-Fixture
  Set-FixtureRoadmap $root "[ADR-0001](adr/0001-first-decision.md) |`n| R2" "[ADR-0001](adr/0001-first-decision.md) |`n`n| R2"
  Test-Reports 'an item row cut off its table by a blank line' $root `
    "docs/roadmap.md:15: [roadmap] R2 looks like an item row but is in no item table"
  $root = New-Fixture
  Set-FixtureRoadmap $root "| done | finished, and the row names what closed it |" "| done | finished, and the row names what closed it |`n| R7 | A row in the legend | open | | S | routine | [base](subsystems/base.md) |"
  Test-Reports 'an item row in a prose table' $root `
    "docs/roadmap.md:8: [roadmap] R7 looks like an item row but is in no item table"
  $root = New-Fixture
  Set-FixtureFile $root 'docs/roadmap.md' "# Roadmap`n`nNothing yet.`n"
  Test-Reports 'a roadmap with no item rows' $root "docs/roadmap.md:1: [roadmap] no item rows"
  $root = New-Fixture
  Set-FixtureFile $root 'README.md' ((Get-Content -LiteralPath (Join-Path $root 'README.md') -Raw).Replace("- [docs/roadmap.md](docs/roadmap.md)`n", ''))
  Test-Reports 'a root README that does not link the roadmap' $root `
    'README.md:1: [readme] the root README does not link docs/roadmap.md'
  $root = New-Fixture
  Remove-Item -LiteralPath (Join-Path $root 'docs/roadmap.md')
  Set-FixtureFile $root 'README.md' ((Get-Content -LiteralPath (Join-Path $root 'README.md') -Raw).Replace("- [docs/roadmap.md](docs/roadmap.md)`n", ''))
  Test-Passes 'a tree with no roadmap owes no link to one' $root

  # Roadmap T255: a proposed ADR that a done row cites has an acceptance row, one whose item begins
  # 'Accept ADR-NNNN'. The fixture's two ADRs are accepted (R1 is done and cites ADR-0001, and owes
  # nothing); each case adds a third, proposed, and rows that cite it. T1 is line 20.
  Write-Host 'case: a proposed ADR and its acceptance row'
  function Add-ProposedAdr([string]$root, [int]$number) {
    $n = '{0:0000}' -f $number
    Set-FixtureFile $root "docs/adr/$n-decision-$number.md" "# ADR-${n}: Decision $number`n`n- **Status:** Proposed`n- **Date:** 2026-01-0$number`n"
    Add-FixtureLine $root 'docs/adr/README.md' "| [$n]($n-decision-$number.md) | Decision $number | Proposed |`n"
  }
  $citedByT1 = 'done (2026-01-02, 2ce98b21; ADR-0003 proposed)'

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Set-FixtureRoadmap $root 'done (2026-01-02, 2ce98b21)' $citedByT1
  Test-Reports 'a proposed ADR a done row cites, with no acceptance row, is named at that row' $root `
    "docs/roadmap.md:20: [roadmap] ADR-0003 is proposed and the done row T1 cites it, but no acceptance row names it: add a row whose item begins 'Accept ADR-0003'"
  Add-FixtureLine $root 'docs/roadmap.md' "| T3 | Accept ADR-0003 | blocked (the owner's review) | T1 | S | design | [ADR-0003](adr/0003-decision-3.md) |`n"
  Test-Passes 'and with its acceptance row it passes' $root

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Set-FixtureRoadmap $root '[E1](experiments/e1-thing.md)' '[the decision](adr/0003-decision-3.md)'
  Test-Reports 'a done row that only links the ADR''s file cites it' $root `
    'docs/roadmap.md:20: [roadmap] ADR-0003 is proposed and the done row T1 cites it'

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Set-FixtureFile $root 'docs/roadmap.md' ($fixtureRoadmap.Replace('done (ADR-0001)', 'done (ADR-0001, ADR-0003)').Replace('done (2026-01-02, 2ce98b21)', $citedByT1))
  Test-Reports 'every done row that cites it is named, at the first one''s line' $root `
    'docs/roadmap.md:13: [roadmap] ADR-0003 is proposed and the done rows R1, T1 cite it'
  $result = Invoke-Check $root
  Test-That 'and it is one problem, not one a citing row' { $result.Out -match 'docs-check: 1 problem\(s\)' }

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Set-FixtureRoadmap $root 'done (2026-01-02, 2ce98b21)' $citedByT1
  Add-FixtureLine $root 'docs/roadmap.md' "| T3 | The owner's look at ADR-0003 | blocked (the owner's review) | T1 | S | design | [ADR-0003](adr/0003-decision-3.md) |`n"
  Test-Reports 'a row that names the ADR but does not begin Accept is not its acceptance' $root `
    'ADR-0003 is proposed and the done row T1 cites it, but no acceptance row names it'

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Set-FixtureRoadmap $root 'done (2026-01-02, 2ce98b21)' $citedByT1
  Add-FixtureLine $root 'docs/roadmap.md' "| T3 | Accept ADR-0001: the first decision, which ADR-0003 builds on | blocked (the owner's review) | T1 | S | design | [ADR-0001](adr/0001-first-decision.md) |`n"
  Test-Reports 'an acceptance row accepts only the ADRs at the head of its item' $root `
    'ADR-0003 is proposed and the done row T1 cites it, but no acceptance row names it'

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Add-ProposedAdr $root 4
  Set-FixtureRoadmap $root 'done (2026-01-02, 2ce98b21)' 'done (2026-01-02, 2ce98b21; ADR-0003 and ADR-0004 proposed)'
  Test-Reports 'each proposed ADR is its own problem' $root 'ADR-0004 is proposed and the done row T1 cites it'
  Add-FixtureLine $root 'docs/roadmap.md' "| T3 | Accept ADR-0003 and ADR-0004: two decisions | blocked (the owner's review) | T1 | S | design | [ADR-0003](adr/0003-decision-3.md) |`n"
  Test-Passes 'one acceptance row may name several ADRs at its head' $root

  $root = New-Fixture
  Add-ProposedAdr $root 3
  Set-FixtureRoadmap $root '| R2 | The shape |' '| R2 | The shape, after ADR-0003 |'
  Test-Passes 'a proposed ADR that only an open row cites owes no acceptance row yet' $root

  Write-Host 'case: code-to-doc citations'
  # The fixture's source files spell a page `<name>@MD@`, turned into `.md` as the file is written,
  # so this test file is not itself read as citing pages the real tree does not have.
  function Set-SourceFixture([string]$root, [string]$rel, [string]$text) { Set-FixtureFile $root $rel ($text.Replace('@MD@', '.md')) }
  $citingPage = @'
# base (core)

**Purpose.** The bottom of the tree.

## C. The evaluation

## `--animate [clip]` and `--speed <x>`: a character that moves

```text
## Not a heading, in a fence
```
'@
  $root = New-Fixture
  Set-FixtureFile $root 'docs/subsystems/base.md' $citingPage
  Set-SourceFixture $root 'core/base/src/base.cpp' @'
// A heading in full (docs/subsystems/base@MD@, "base (core)"), a bold lead-in (base@MD@, "Purpose"),
// the first words of a heading (base@MD@, "C. The"), a heading's name without its enumerator and
// with its code spans as plain text (base@MD@, "The evaluation", "--animate [clip] and --speed"),
// and one wrapped over two lines (docs/subsystems/base@MD@,
// "The
// evaluation").
const char* k_text = "two literals (base@MD@, " "Not a citation)";
'@
  Set-SourceFixture $root 'core/base/base.schema' "/// A schema comment (docs/subsystems/base@MD@, `"Purpose`").`n"
  Set-SourceFixture $root 'tools/thing.ps1' "# A script comment (base@MD@,`n#   `"Purpose`").`n"
  Test-Passes 'citations of headings, bold lead-ins, first words, lists and wrapped lines pass' $root
  Test-That 'the report counts the citations' { (Invoke-Check $root).Out -match ', 8 citations\)' }

  $root = New-Fixture
  Set-FixtureFile $root 'docs/subsystems/base.md' $citingPage
  Set-SourceFixture $root 'core/base/src/base.cpp' "// line one`n// The evaluation's rule (docs/subsystems/base@MD@, `"The evaluations`").`n"
  Test-Reports 'a text that is no heading names the file, the line and the nearest heading' $root `
    'core/base/src/base.cpp:2: [citation] "The evaluations" is not a heading or bold lead-in of docs/subsystems/base.md; the nearest is "C. The evaluation" (line 5)'
  $root = New-Fixture
  Set-FixtureFile $root 'docs/subsystems/base.md' $citingPage
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (base@MD@, `"Purpose of`")`n"
  Test-Reports 'the first words of a heading are whole words' $root '[citation] "Purpose of" is not a heading or bold lead-in'
  $root = New-Fixture
  Set-FixtureFile $root 'docs/subsystems/base.md' $citingPage
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (base@MD@, `"Not a heading, in a fence`")`n"
  Test-Reports 'a heading inside a code fence is not a heading' $root '[citation] "Not a heading, in a fence" is not a heading'
  $root = New-Fixture
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (base@MD@, `"Purpose`", `"Gone`")`n"
  Test-Reports 'each text of a list is checked' $root '[citation] "Gone" is not a heading or bold lead-in of docs/subsystems/base.md'
  $root = New-Fixture
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (docs/subsystems/gone@MD@, `"Purpose`")`n"
  Test-Reports 'a page that does not exist' $root "core/base/src/base.cpp:1: [citation] the cited page 'docs/subsystems/gone.md' does not exist"
  $root = New-Fixture
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (nowhere@MD@, `"Purpose`")`n"
  Test-Reports 'a bare name that is no page' $root "[citation] the cited page 'nowhere.md' is no page in the tree"
  $root = New-Fixture
  Set-FixtureFile $root 'docs/plan/e1-thing.md' "# E1 again`n"
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (e1-thing@MD@, `"E1 again`")`n"
  Test-Reports 'a bare name two pages share' $root "[citation] the cited page 'e1-thing.md' names 2 pages; give its directory"
  $root = New-Fixture
  Set-SourceFixture $root 'core/base/src/base.cpp' "// (../../../docs/experiments/e1-thing@MD@, `"E1`")`n"
  Test-Passes 'a path relative to the citing file' $root
  $root = New-Fixture
  Set-SourceFixture $root 'docs/subsystems/notes.txt' "(base@MD@, `"Gone`")`n"
  Set-SourceFixture $root 'docs/plan/02-more.md' "# More`n`nSee (base@MD@, `"Gone`").`n"
  Add-FixtureLine $root 'docs/plan/README.md' "| [02-more](02-more.md) | more |`n"
  Test-Passes 'a page and a file of no source kind are not read for citations' $root
  $root = New-Fixture
  # Written directly: Set-FixtureFile makes every file LF.
  New-Item -ItemType Directory -Force -Path (Join-Path $root 'core/base/src') | Out-Null
  [IO.File]::WriteAllText((Join-Path $root 'core/base/src/base.cpp'),
    "// (base@MD@, `"Gone`")`r`n// (base@MD@, `"Purpose`")`r`n// (base@MD@, `"Gone too`")`r`n".Replace('@MD@', '.md'))
  Test-Reports 'a file with CRLF line endings reports the same lines' $root 'core/base/src/base.cpp:3: [citation] "Gone too"'

  Write-Host 'case: one run, every problem'
  $root = New-Fixture
  Set-FixtureFile $root 'core/math/CMakeLists.txt' "engine_module(NAME math LAYER core DEPS base)`n"
  Set-FixtureReadme $root '`containers` |' '`containers`, `math` |'
  Set-FixtureFile $root 'docs/subsystems/ghost.md' "# ghost (core)`n`n**Purpose.** Gone.`n"
  Add-FixtureLine $root 'docs/plan/01-shape.md' "`nSee [nothing](../adr/0009-missing.md).`n"
  $result = Invoke-Check $root
  Test-That 'three problems, three lines, one run' {
    ($result.Code -eq 1) -and
    ($result.Out -match 'docs-check: 3 problem\(s\)') -and
    $result.Out.Contains("module 'math' has no") -and
    $result.Out.Contains("no module 'ghost' is declared") -and
    $result.Out.Contains("'../adr/0009-missing.md' does not exist")
  }
  Test-That 'the problems are sorted by file and line' {
    $lines = @($result.Out -split "`n" | Where-Object { $_ -match '^\s+\S+:\d+: \[' } | ForEach-Object { $_.Trim() })
    ($lines.Count -eq 3) -and ($lines[0] -like 'core/math/*') -and ($lines[1] -like 'docs/plan/*') -and ($lines[2] -like 'docs/subsystems/*')
  }
} finally {
  foreach ($root in $roots) {
    if ($KeepTemp) {
      Write-Host "kept $root"
    } else {
      Remove-Item -Recurse -Force -LiteralPath $root -ErrorAction SilentlyContinue
    }
  }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed:" -ForegroundColor Red
  foreach ($f in $failures) { Write-Host "  - $f" }
  exit 1
}
Write-Host "docs-check: $checks checks passed" -ForegroundColor Green
exit 0
