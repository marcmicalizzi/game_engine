#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for tools/lib/Affected.psm1, the rule behind `tools/dev.ps1 test -Affected`. Runs under
  CTest as `tools.affected`.

.DESCRIPTION
  The rule decides which tests an agent runs before handing a branch back, so a hole in it is a
  defect that reaches the merge gate unseen. It is tested as a rule over a small module graph
  written here — nothing reads git. One section reads a configured tree, when it is named (CTest
  names its own): every target a module's test runs is the module's own or one its tests declare
  they start (roadmap T264), and every target a test that is no module's runs is one it declares
  where it is registered (roadmap T279); without -BuildDir that section says it is skipped.

      pwsh tools/affected.Tests.ps1 [-BuildDir build/<preset> -NinjaExe <ninja>]
#>
[CmdletBinding()]
param(
  [string]$BuildDir = '',
  [string]$NinjaExe = ''
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/Affected.psm1') -Force

$failures = New-Object System.Collections.Generic.List[string]
$checks = 0
function Test-That([string]$what, [scriptblock]$condition) {
  $script:checks++
  $ok = $false
  try { $ok = [bool](& $condition) } catch { Write-Host "       threw: $($_.Exception.Message)"; $ok = $false }
  if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $failures.Add($what) }
}

$layers = @('core', 'foundation', 'domain', 'systems', 'apps', 'game')
function M([string]$name, [string]$layer, [string]$path, [string[]]$deps = @(), [switch]$Optional) {
  [pscustomobject]@{ name = $name; layer = $layer; path = $path; optional = [bool]$Optional; deps = $deps }
}
# A graph with the shapes the real one has: a chain, a leaf, a module nested under another's
# directory, a capability nobody depends on, and two hosts.
$modules = @(
  (M 'base' 'core' 'core/base'),
  (M 'schema' 'core' 'core/schema' @('base')),
  (M 'schema_types' 'core' 'core/schema/types' @('schema')),
  (M 'math' 'core' 'core/math' @('base')),
  (M 'io' 'foundation' 'foundation/io' @('base')),
  (M 'gfx' 'domain' 'domain/gfx' @('base', 'math', 'io')),
  (M 'physics' 'domain' 'domain/physics' @('base', 'math')),
  (M 'sky' 'domain' 'domain/sky' @('base', 'math') -Optional),
  (M 'renderer' 'systems' 'systems/renderer' @('base', 'gfx')),
  (M 'cloth_schemas' 'core' 'systems/cloth' @('base', 'schema') -Optional),
  (M 'cloth' 'systems' 'systems/cloth' @('base', 'physics', 'cloth_schemas') -Optional),
  (M 'engine_view' 'apps' 'apps/engine_view' @('base', 'renderer')),
  (M 'engine_cli' 'apps' 'apps/engine_cli' @('base', 'io'))
)
function Affected([string[]]$changed) { Get-AffectedTests -Modules $modules -Layers $layers -Changed $changed }
function Runs($r, [string]$test) { $r.All -or ($test -match $r.Filter) }

Write-Host 'a leaf'
$r = Affected @('domain/physics/src/solver.cpp')
Test-That 'a changed module and what depends on it, and nothing above it when it is no capability' { ($r.Modules -join ',') -eq 'cloth,physics' }
Test-That 'its tests and its bench run' { (Runs $r 'physics') -and (Runs $r 'bench.physics') -and (Runs $r 'cloth') }
Test-That 'and a part of its tests registered on its own as <module>.<part>' { (Runs $r 'physics.long_flight') -and -not (Runs $r 'gfx.long_flight') }
Test-That 'an unrelated module does not' { -not (Runs $r 'gfx') -and -not (Runs $r 'renderer') -and -not (Runs $r 'engine_view') }
Test-That 'a name that only contains the module name does not match' { -not (Runs $r 'physics_extra') -and -not (Runs $r 'my.physics') }
Test-That 'the lint, the licence check and the documentation check always run' { (Runs $r 'lint.banned_patterns') -and (Runs $r 'lint.licenses') -and (Runs $r 'docs_check') }
Test-That 'and the structure check, but not its own tests' { (Runs $r 'structure_check') -and -not (Runs $r 'tools.structure_check') }
Test-That 'the tools own tests do not' { -not (Runs $r 'tools.lint') -and -not $r.Tools }

Write-Host 'a module in the middle'
$r = Affected @('domain/gfx/shaders/scene.slang')
Test-That 'reaches its dependents transitively' { ($r.Modules -join ',') -eq 'engine_view,gfx,renderer' }
Test-That 'and not a host that does not link it' { -not (Runs $r 'engine_cli') }
Test-That 'a shader edit runs the shader pool''s check, which holds the one-compile ceiling (F31)' { (Runs $r 'build.shader_pool') -and -not (Runs $r 'build.shader_pool_extra') }

Write-Host 'the bottom'
$r = Affected @('core/base/include/core/base/types.h')
Test-That 'reaches every module' { $r.Modules.Count -eq $modules.Count -and -not $r.All }

Write-Host 'nested directories'
$r = Affected @('core/schema/types/a.schema')
Test-That 'a file belongs to the deepest module that holds it' { ($r.Changed -join ',') -eq 'schema_types' }
$r = Affected @('core/schema/src/reader.cpp')
Test-That 'and the outer module keeps its own' { ($r.Changed -join ',') -eq 'schema' -and ($r.Modules -contains 'schema_types') }

Write-Host 'a capability'
$r = Affected @('domain/sky/src/earth.cpp')
Test-That 'selects itself' { $r.Modules -contains 'sky' }
Test-That 'and every module above its layer, which may link it into a host or a test' {
  ($r.Modules -contains 'renderer') -and ($r.Modules -contains 'cloth') -and ($r.Modules -contains 'engine_view') -and ($r.Modules -contains 'engine_cli')
}
Test-That 'but nothing at or below its layer that does not depend on it' { -not ($r.Modules -contains 'gfx') -and -not ($r.Modules -contains 'physics') -and -not ($r.Modules -contains 'base') }
Test-That 'and says why' { @($r.Notes | Where-Object { $_ -match 'sky is a capability' }).Count -eq 1 }
$r = Affected @('systems/cloth/src/cloth.cpp')
Test-That 'a capability in a higher layer reaches only what is above it' { ($r.Modules -join ',') -eq 'cloth,cloth_schemas,engine_cli,engine_view' }
Test-That 'a file in a directory two modules share belongs to both' { ($r.Changed -join ',') -eq 'cloth,cloth_schemas' }
Test-That 'and its schema types, a module at the bottom, do not drag in everything above the bottom' {
  -not ($r.Modules -contains 'gfx') -and -not ($r.Modules -contains 'physics') -and -not ($r.Modules -contains 'renderer')
}

Write-Host 'what everything is built from'
foreach ($path in 'cmake/EngineModule.cmake', 'CMakeLists.txt', 'CMakePresets.json', 'core/CMakeLists.txt',
                  'tests/support/test_main.cpp', 'third_party/doctest/doctest.h', 'tools/schemac/main.cpp',
                  'content/test-scenes/desert-erg/scene.json') {
  $r = Affected @($path)
  Test-That "$path selects everything, and says so" { $r.All -and $r.Reason -and $null -eq $r.Filter }
}

Write-Host 'what tests nothing'
foreach ($path in 'docs/plan/04-renderer.md', 'AGENTS.md', 'domain/gfx/README.md', 'content/test-scenes/desert-erg/README.md',
                  '.github/workflows/ci.yml', '.clang-format') {
  $r = Affected @($path)
  Test-That "$path selects only the checks that always run" { -not $r.All -and $r.Modules.Count -eq 0 -and (Runs $r 'docs_check') -and (Runs $r 'structure_check') -and -not (Runs $r 'gfx') }
}
$r = Affected @()
Test-That 'no change at all is the same' { -not $r.All -and $r.Modules.Count -eq 0 -and (Runs $r 'lint.banned_patterns') }

Write-Host 'the tools'
$r = Affected @('tools/lint.ps1')
Test-That 'a script selects the tools own tests and no module' { $r.Tools -and (Runs $r 'tools.lint') -and (Runs $r 'tools.affected') -and $r.Modules.Count -eq 0 }

Write-Host 'a capability this preset switched off'
$r = Affected @('domain/ruins/src/blocks.cpp')
Test-That 'is not tested by this preset, and the run says so instead of testing everything' {
  -not $r.All -and $r.Modules.Count -eq 0 -and @($r.Notes | Where-Object { $_ -match 'not in this preset' }).Count -eq 1
}

Write-Host 'several at once'
$r = Affected @('domain\physics\src\solver.cpp', 'tools/lint.ps1', 'docs/adr/README.md')
Test-That 'backslashes are paths too, and the sets add up' { ($r.Modules -join ',') -eq 'cloth,physics' -and $r.Tools }
$r = Affected @('domain/physics/src/solver.cpp', 'cmake/EngineModule.cmake')
Test-That 'one path that selects everything is enough' { $r.All }

Write-Host 'build -Affected: the targets'
$ninja = ConvertFrom-NinjaTargets -Lines @(
  'engine_physics: phony', 'engine_physics_tests: phony', 'engine_physics_bench: phony', 'engine_cloth_impl: phony',
  'engine_cloth_tests: phony', 'engine_gfx: phony', 'engine_gfx_tests: phony', 'engine_engine_view: phony',
  'engine_engine_view_tests: phony', 'domain/physics/libengine_physics.a: CXX_STATIC_LIBRARY_LINKER__engine_physics_Debug',
  'all: phony', '')
Test-That 'ninja''s phony aliases are the target names, and its files are not' {
  ($ninja -contains 'engine_physics') -and ($ninja -contains 'all') -and -not ($ninja -match '/') -and $ninja.Count -eq 10
}
$r = Affected @('domain/physics/src/solver.cpp')
$t = Get-AffectedTargets -Modules $r.Modules -Available $ninja
Test-That 'each affected module''s library, archive, tests and bench that the tree has, sorted' {
  ($t -join ',') -eq 'engine_cloth_impl,engine_cloth_tests,engine_physics,engine_physics_bench,engine_physics_tests'
}
Test-That 'and nothing the change cannot reach' { -not ($t -contains 'engine_gfx') -and -not ($t -contains 'engine_engine_view') -and -not ($t -contains 'all') }
$r = Affected @('domain/gfx/src/device.cpp')
$t = Get-AffectedTargets -Modules $r.Modules -Available $ninja
Test-That 'an app that links the changed module is a module of the set, so its binary and its end-to-end tests build' {
  ($t -contains 'engine_engine_view') -and ($t -contains 'engine_engine_view_tests') -and -not ($t -contains 'engine_physics')
}
Test-That 'a change no module holds builds nothing' { (Get-AffectedTargets -Modules @() -Available $ninja).Count -eq 0 }
$ninjaApps = $ninja + @('engine_engine_cli', 'engine_engine_cli_tests')
$r = Affected @('tools/export-game-sdk.ps1')
$t = Get-AffectedTargets -Modules $r.Modules -Apps $r.Apps -Available $ninjaApps
Test-That 'a tools/-only change names every app of the graph, because the tools tests start them' { ($r.Apps -join ',') -eq 'engine_cli,engine_view' }
Test-That 'and builds their binaries, not their tests (tools.game_sdk runs engine-view)' {
  ($t -join ',') -eq 'engine_engine_cli,engine_engine_view'
}
# T225: platform.error_mode is `add_test(NAME platform.error_mode COMMAND
# engine_platform_error_mode_probe)`, an executable no module target builds, so the affected build
# left it out and CTest reported the selected test Not Run. CTest's listing names the target's file
# whether it is built or not; a script's test names one through `$<TARGET_FILE:...>`.
$listing = @{ kind = 'ctestInfo'; tests = @(
    @{ name = 'physics'; command = @('C:/b/domain/physics/engine_physics_tests.exe') },
    @{ name = 'physics.error_mode'; command = @('C:/b/domain/physics/engine_physics_error_mode_probe.exe') },
    @{ name = 'physics.script'; command = @('C:/pwsh.exe', '-File', 'C:/src/tools/x.ps1', '-Exe', 'C:/b/bin/engine_physics_probe2') },
    @{ name = 'gfx.helper'; command = @('C:\b\domain\gfx\engine_gfx_helper.exe') },
    @{ name = 'disabled.one' }) } | ConvertTo-Json -Depth 5
$ninjaHelpers = $ninja + @('engine_physics_error_mode_probe', 'engine_physics_probe2', 'engine_gfx_helper')
$r = Affected @('domain/physics/src/solver.cpp')
$h = Get-TestHelperTargets -Json $listing -Filter $r.Filter -Available $ninjaHelpers
Test-That 'a selected test whose command is an executable of its own brings that executable' {
  ($h -contains 'engine_physics_error_mode_probe') -and ($h -contains 'engine_physics_probe2')
}
Test-That 'and a test the set does not select brings nothing, nor does a command that names no target' {
  -not ($h -contains 'engine_gfx_helper') -and -not ($h -contains 'pwsh') -and $h.Count -eq 3
}
$t = Get-AffectedTargets -Modules $r.Modules -Helpers $h -Available $ninjaHelpers
Test-That 'the build list carries the helpers beside the module targets' {
  ($t -contains 'engine_physics_error_mode_probe') -and ($t -contains 'engine_physics_tests') -and -not ($t -contains 'engine_gfx_helper')
}
$phony = @{ kind = 'ctestInfo'; tests = @(
    @{ name = 'physics.words'; command = @('C:/pwsh.exe', '-File', 'C:/src/tools/y.ps1', '-Mode', 'all', 'C:/src/test', 'C:/b/install') },
    @{ name = 'physics.outside'; command = @('C:/elsewhere/engine_physics_probe2.exe') }) } | ConvertTo-Json -Depth 5
$ninjaCmake = $ninjaHelpers + @('test', 'install', 'edit_cache')
Test-That 'CMake''s own phony targets are never helpers, and under -BuildDir only paths under the build directory count' {
  @(Get-TestHelperTargets -Json $phony -Filter $r.Filter -Available $ninjaCmake).Count -eq 1 -and
    @(Get-TestHelperTargets -Json $phony -Filter $r.Filter -Available $ninjaCmake -BuildDir 'C:\b').Count -eq 0 -and
    ((Get-TestHelperTargets -Json $listing -Filter $r.Filter -Available $ninjaHelpers -BuildDir 'C:\b') -join ',') -eq ($h -join ',')
}
Test-That 'everything selected takes every test''s helper, and an empty listing none' {
  ((Get-TestHelperTargets -Json $listing -Filter $null -Available $ninjaHelpers) -contains 'engine_gfx_helper') -and
  (@(Get-TestHelperTargets -Json '' -Filter $r.Filter -Available $ninjaHelpers).Count -eq 0)
}
$r = Affected @('domain/physics/src/solver.cpp', 'docs/adr/README.md')
Test-That 'a change that does not reach the tools tests names no app' { $r.Apps.Count -eq 0 -and -not $r.Tools }
$r = Affected @('domain/physics/src/solver.cpp', 'tools/lint.ps1')
$t = Get-AffectedTargets -Modules $r.Modules -Apps $r.Apps -Available $ninjaApps
Test-That 'a module and a script: the module''s targets and the apps together' {
  ($t -contains 'engine_physics_tests') -and ($t -contains 'engine_engine_view') -and ($t -contains 'engine_engine_cli') -and -not ($t -contains 'engine_engine_view_tests')
}
$r = Affected @('CMakeLists.txt')
Test-That 'when everything is selected the apps are named too' { $r.All -and ($r.Apps -join ',') -eq 'engine_cli,engine_view' }

Write-Host 'the test edges (roadmap T31): the same shapes, with what each module''s tests link and start'
# test_reach as cmake/EngineTestReach.cmake writes it. renderer's tests link sky, which renderer
# does not depend on; engine_cli's tests start engine-view (add_dependencies), so they reach all
# engine_view links; engine_view's start a game module (game/walk) and compile a shared test file
# from apps/tests; every test links the test main. gfx's row leaves out a dependency on purpose:
# the graph's dependencies count whatever the closure says.
function E([string]$name, [string]$layer, [string]$path, [string[]]$deps, [string[]]$reach, [string[]]$files = @(), [string[]]$dirs = @(), [switch]$Optional) {
  [pscustomobject]@{ name = $name; layer = $layer; path = $path; optional = [bool]$Optional; deps = $deps
                     test_reach = [pscustomobject]@{ modules = $reach; files = $files; dirs = $dirs } }
}
$main = @('tests/support/test_main.cpp')
$edgeModules = @(
  (E 'base' 'core' 'core/base' @() @('base') $main),
  (E 'schema' 'core' 'core/schema' @('base') @('base', 'schema') $main),
  (E 'schema_types' 'core' 'core/schema/types' @('schema') @('base', 'schema', 'schema_types') $main),
  (E 'math' 'core' 'core/math' @('base') @('base', 'math') $main),
  (E 'io' 'foundation' 'foundation/io' @('base') @('base', 'io') $main),
  (E 'gfx' 'domain' 'domain/gfx' @('base', 'math', 'io') @('base', 'gfx') $main),
  (E 'physics' 'domain' 'domain/physics' @('base', 'math') @('base', 'math', 'physics') $main),
  (E 'sky' 'domain' 'domain/sky' @('base', 'math') @('base', 'math', 'sky') $main -Optional),
  (E 'renderer' 'systems' 'systems/renderer' @('base', 'gfx') @('base', 'gfx', 'io', 'math', 'renderer', 'sky') $main),
  (E 'cloth_schemas' 'core' 'systems/cloth' @('base', 'schema') @('base', 'cloth_schemas', 'schema') $main -Optional),
  (E 'cloth' 'systems' 'systems/cloth' @('base', 'physics', 'cloth_schemas') @('base', 'cloth', 'cloth_schemas', 'math', 'physics', 'schema') $main -Optional),
  (E 'engine_view' 'apps' 'apps/engine_view' @('base', 'renderer') @('base', 'engine_view', 'gfx', 'io', 'math', 'renderer', 'sky') ($main + 'apps/tests/host_tests.cpp') @('game/walk')),
  (E 'engine_cli' 'apps' 'apps/engine_cli' @('base', 'io') @('base', 'engine_cli', 'engine_view', 'gfx', 'io', 'math', 'renderer', 'sky') $main @('game/walk'))
)
function Edges([string[]]$changed, [object[]]$mentions = @()) {
  Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed $changed -Mentions $mentions
}
# (Not `R`: that is PowerShell's alias of Invoke-History, and an alias wins over a function.)
function Ref([string]$kind, [string]$target, [string]$file, [string]$why = '') { [pscustomobject]@{ kind = $kind; target = $target; file = $file; why = $why } }

$r = Edges @('domain/sky/src/earth.cpp')
Test-That 'a capability reaches the tests that link it, and not everything above its layer' { ($r.Modules -join ',') -eq 'engine_cli,engine_view,renderer,sky' }
Test-That 'renderer''s tests link it without renderer depending on it' { Runs $r 'renderer' }
Test-That 'cloth, above its layer and linking none of it, is not selected now' { -not (Runs $r 'cloth') -and -not $r.All }
$r = Edges @('systems/renderer/src/frame.cpp')
Test-That 'a test that starts an app reaches what the app links (engine_cli starts engine-view)' { ($r.Modules -join ',') -eq 'engine_cli,engine_view,renderer' }
$r = Edges @('core/math/src/vec.cpp')
Test-That 'a dependency the closure left out still counts through the graph (gfx on math)' { $r.Modules -contains 'gfx' -and $r.Modules -contains 'physics' -and -not ($r.Modules -contains 'io') }
$r = Edges @('domain/physics/src/solver.cpp')
Test-That 'a leaf reaches what links it' { ($r.Modules -join ',') -eq 'cloth,physics' }

# T264: a test that starts an executable is built with it. platform.error_mode runs a probe no
# module target links; platform's test target names it with add_dependencies where the probe is
# declared, cmake/EngineTestReach.cmake writes it into the row's `test_reach.starts`, and the build
# list takes it by name. Here gfx's tests start a probe declared in physics' directory (so gfx's
# reach holds physics); `-Start` is the edge's line, and without it the probe is not asked for.
function StartGraph([switch]$Start) {
  $g = @(
    (E 'base' 'core' 'core/base' @() @('base') $main),
    (E 'physics' 'domain' 'domain/physics' @('base') @('base', 'physics') $main),
    (E 'gfx' 'domain' 'domain/gfx' @('base') @('base', 'gfx', 'physics') $main)
  )
  if ($Start) { $g[2].test_reach | Add-Member -NotePropertyName starts -NotePropertyValue @('engine_physics_probe') }
  return , $g
}
$startNinja = @('engine_base', 'engine_base_tests', 'engine_physics', 'engine_physics_tests', 'engine_physics_probe',
                'engine_gfx', 'engine_gfx_tests')
$graph = StartGraph -Start
$r = Get-AffectedTests -Modules $graph -Layers $layers -Changed @('domain/gfx/src/device.cpp')
$t = Get-AffectedTargets -Modules $r.Modules -Graph $graph -Available $startNinja
Test-That 'what a selected module''s tests start is in the build list, though nothing of its own module changed' {
  ($r.Modules -join ',') -eq 'gfx' -and ($t -join ',') -eq 'engine_gfx,engine_gfx_tests,engine_physics_probe'
}
$r = Get-AffectedTests -Modules $graph -Layers $layers -Changed @('domain/physics/src/probe_main.cpp')
$t = Get-AffectedTargets -Modules $r.Modules -Graph $graph -Available $startNinja
Test-That 'a change where the probe is selects the tests that start it, and builds it' {
  ($r.Modules -join ',') -eq 'gfx,physics' -and ($t -contains 'engine_physics_probe') -and ($t -contains 'engine_gfx_tests')
}
$bare = StartGraph
$r = Get-AffectedTests -Modules $bare -Layers $layers -Changed @('domain/gfx/src/device.cpp')
Test-That 'with the edge''s line taken out the probe is not built (what T264 found)' {
  -not ((Get-AffectedTargets -Modules $r.Modules -Graph $bare -Available $startNinja) -contains 'engine_physics_probe')
}
Test-That 'a start this tree has no target for (a Windows probe on Linux) is not asked for, and no graph adds nothing' {
  -not ((Get-AffectedTargets -Modules @('gfx') -Graph $graph -Available @('engine_gfx', 'engine_gfx_tests')) -contains 'engine_physics_probe') -and
  ((Get-AffectedTargets -Modules @('gfx') -Available $startNinja) -join ',') -eq 'engine_gfx,engine_gfx_tests'
}

# What the tree check reads of a listing: each module test (`<m>`, `<m>.<part>`, `bench.<m>`), how
# many of them carry a command and how many name a target, and the targets that are not the
# module's own (-Own: module name to its own targets and starts). Counting the commands is what
# makes a green mean something: a listing whose `add_test` lines read with no words (a CMake format
# the reader does not know, a regex slip, a `NOT_AVAILABLE` branch) reads every test and checks
# none, which is how CTest's own listing passed the probe before T264 read the CTest files.
function Read-TreeTests([string]$Listing, $Own, [string[]]$Targets, [string]$BuildDir) {
  $candidates = New-Object System.Collections.Generic.List[object]
  $count = 0; $withCommand = 0; $withHelper = 0
  if ($Listing -and $Listing.Trim()) {
    foreach ($test in @(($Listing | ConvertFrom-Json).tests)) {
      if (-not $test) { continue }
      $name = [string]$test.name
      $module = if ($name -match '^bench\.(.+)$') { $Matches[1] } else { ($name -split '\.')[0] }
      if (-not $Own.ContainsKey($module)) { continue }
      $count++
      if (@($test.command | Where-Object { $_ }).Count -gt 0) { $withCommand++ }
      $one = @{ kind = 'ctestInfo'; tests = @($test) } | ConvertTo-Json -Depth 32
      $helpers = @(Get-TestHelperTargets -Json $one -Filter $null -Available $Targets -BuildDir $BuildDir)
      if ($helpers.Count -gt 0) { $withHelper++ }
      foreach ($helper in $helpers) {
        if (-not $Own[$module].Contains($helper)) { $candidates.Add([pscustomobject]@{ Test = $name; Module = $module; Helper = $helper }) }
      }
    }
  }
  return [pscustomobject]@{ Read = $count; WithCommand = $withCommand; WithHelper = $withHelper; Candidates = $candidates }
}
# The check passes only when it read module tests, every one with a command, and some naming a target.
function Test-TreeRead($Counted) { $Counted.Read -gt 0 -and $Counted.WithCommand -eq $Counted.Read -and $Counted.WithHelper -gt 0 }
# A helper name that is not a target's own is the same target when ninja's query (-Files,
# ConvertFrom-NinjaQuery's) gives it a file of one of -Own's names: on Linux an app's OUTPUT name.
function Test-SameTarget($Files, [string]$Helper, $Own) {
  if (-not $Files.ContainsKey($Helper)) { return $false }
  foreach ($o in $Own) {
    if (-not $Files.ContainsKey($o)) { continue }
    if ($Files[$o].Contains($Helper)) { return $true }
    foreach ($f in $Files[$Helper]) { if ($f -cne $Helper -and $Files[$o].Contains($f)) { return $true } }
  }
  return $false
}

$cannedQuery = @(
  'engine-host:', '  input: phony', '    bin/engine-host', '  outputs:', '    all',
  'engine_engine_host:', '  input: phony', '    bin/engine-host', '  outputs:',
  'engine-mcp:', '  input: phony', '    bin/engine-mcp', '  outputs:',
  'engine_ordered:', '  input: phony', '    lib/libengine_ordered.a', '    || bin/engine-mcp', '  outputs:',
  'engine_implicit:', '  input: phony', '    lib/libengine_implicit.a', '    | bin/engine-mcp', '  outputs:',
  'bin/engine-host:', '  input: CXX_EXECUTABLE_LINKER__engine_engine_host_', '    apps/engine_host/main.cpp.o', '  outputs:')
$cannedFiles = ConvertFrom-NinjaQuery -Lines $cannedQuery
Test-That 'ninja''s query gives a phony alias its explicit input and leaves out implicit and order-only ones' {
  ((@($cannedFiles['engine-host']) | Sort-Object) -join ',') -eq 'bin/engine-host,engine-host' -and
  ((@($cannedFiles['engine_ordered']) | Sort-Object) -join ',') -eq 'engine_ordered,lib/libengine_ordered.a' -and
  ((@($cannedFiles['engine_implicit']) | Sort-Object) -join ',') -eq 'engine_implicit,lib/libengine_implicit.a' -and
  ((@($cannedFiles['bin/engine-host']) | Sort-Object) -join ',') -eq 'bin/engine-host'
}
Test-That 'an alias with the module''s file is its target; another module''s file, or an order-only or implicit input, is not' {
  (Test-SameTarget $cannedFiles 'engine-host' @('engine_engine_host')) -and
  -not (Test-SameTarget $cannedFiles 'engine-mcp' @('engine_engine_host')) -and
  -not (Test-SameTarget $cannedFiles 'engine-mcp' @('engine_ordered')) -and
  -not (Test-SameTarget $cannedFiles 'engine-mcp' @('engine_implicit')) -and
  -not (Test-SameTarget $cannedFiles 'engine-nothing' @('engine_engine_host'))
}

# The CTest files' own form (Get-CTestCommands), written to this run's own scratch folder: a
# bracket name holding `]=]`, the three escapes CMake writes (`\"`, `\$`, `\\`), a property line
# that is not a test, a relative subdirectory, and an absolute one, read from a relative -BuildDir.
$ctestScratch = Join-Path ([System.IO.Path]::GetTempPath()) ("engine-affected-ctest-" + [guid]::NewGuid().ToString('N'))
$ctestOther = Join-Path $ctestScratch 'other'
try {
  [void](New-Item -ItemType Directory -Force -Path (Join-Path $ctestScratch 'b/sub'))
  [void](New-Item -ItemType Directory -Force -Path $ctestOther)
  $ctestOtherCMake = ($ctestOther -replace '\\', '/')
  [System.IO.File]::WriteAllText((Join-Path $ctestScratch 'b/CTestTestfile.cmake'), (@(
    '# CMake generated Testfile',
    'add_test([==[a]=]b]==] "X:/b/bin/p.exe" "q\"x" "d\$y" "s\\z")',
    'set_tests_properties([==[a]=]b]==] PROPERTIES  _BACKTRACE_TRIPLES "x;1;add_test")',
    'subdirs("sub")',
    "subdirs(`"$ctestOtherCMake`")") -join "`n"))
  [System.IO.File]::WriteAllText((Join-Path $ctestScratch 'b/sub/CTestTestfile.cmake'), 'add_test([=[gfx]=] "X:/b/bin/engine_gfx_tests.exe")')
  [System.IO.File]::WriteAllText((Join-Path $ctestOther 'CTestTestfile.cmake'), 'add_test([=[far]=] "X:/b/bin/far.exe" "--x")')
  Push-Location $ctestScratch
  try { $ctestRead = @((Get-CTestCommands -BuildDir 'b') | ConvertFrom-Json).tests } finally { Pop-Location }
  Test-That 'the CTest files read: a bracket name, the three escapes, no property line, both kinds of subdirs' {
    ((@($ctestRead) | ForEach-Object { $_.name }) -join '|') -eq 'a]=]b|gfx|far' -and
    (@($ctestRead[0].command) -join '|') -eq 'X:/b/bin/p.exe|q"x|d$y|s\z' -and
    (@($ctestRead[1].command) -join '|') -eq 'X:/b/bin/engine_gfx_tests.exe' -and
    (@($ctestRead[2].command) -join '|') -eq 'X:/b/bin/far.exe|--x'
  }
  # The same read of the lines CMake writes from 4.4 (roadmap T385; the two forms as 4.3.0 and
  # 4.5.1 wrote one add_test on 2026-12-22): the name quoted, an argument with a backslash in
  # brackets and as written, the rest quoted as before.
  [void](New-Item -ItemType Directory -Force -Path (Join-Path $ctestScratch 'c'))
  [System.IO.File]::WriteAllText((Join-Path $ctestScratch 'c/CTestTestfile.cmake'), (@(
    'add_test("r.1" "X:/b/bin/engine_r_tests.exe" "--duration=true" [[--source-file=*/a.cpp,*\a.cpp]])',
    'set_tests_properties("r.1" PROPERTIES  LABELS "unit;r" _CMAKE_TEST_BUILD_DEPENDS "" _BACKTRACE_TRIPLES "x;1;add_test")',
    'add_test("q\"n" "X:/b/bin/p.exe" [==[a]]b]==] "s\\z")') -join "`n"))
  $ctestQuoted = @((Get-CTestCommands -BuildDir (Join-Path $ctestScratch 'c')) | ConvertFrom-Json).tests
  Test-That 'the CTest files of CMake 4.4 and later read: a quoted name, a bracket argument as written, no property line (T385)' {
    ((@($ctestQuoted) | ForEach-Object { $_.name }) -join '|') -eq 'r.1|q"n' -and
    (@($ctestQuoted[0].command) -join '|') -eq 'X:/b/bin/engine_r_tests.exe|--duration=true|--source-file=*/a.cpp,*\a.cpp' -and
    (@($ctestQuoted[1].command) -join '|') -eq 'X:/b/bin/p.exe|a]]b|s\z'
  }
} finally {
  Remove-Item -LiteralPath $ctestScratch -Recurse -Force -ErrorAction SilentlyContinue
}

$cannedOwn = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::Ordinal)
$cannedSet = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
foreach ($n in @('engine_gfx', 'engine_gfx_tests')) { [void]$cannedSet.Add($n) }
$cannedOwn['gfx'] = $cannedSet
$cannedTargets = @('engine_gfx', 'engine_gfx_tests')
$cannedRead = '{"kind":"ctestInfo","tests":[{"name":"gfx","command":["X:/b/bin/engine_gfx_tests.exe"]},{"name":"lint.banned_patterns","command":["pwsh"]}]}'
$cannedBlind = '{"kind":"ctestInfo","tests":[{"name":"gfx","command":[]},{"name":"bench.gfx"}]}'
$counted = Read-TreeTests -Listing $cannedRead -Own $cannedOwn -Targets $cannedTargets -BuildDir 'X:/b'
Test-That 'the tree check counts a module test with a command naming its own target, and not a test that is no module''s' {
  $counted.Read -eq 1 -and $counted.WithCommand -eq 1 -and $counted.WithHelper -eq 1 -and $counted.Candidates.Count -eq 0 -and (Test-TreeRead $counted)
}
$counted = Read-TreeTests -Listing $cannedBlind -Own $cannedOwn -Targets $cannedTargets -BuildDir 'X:/b'
Test-That 'the tree check fails a listing whose module tests carry no command, though it finds no stray' {
  $counted.Read -eq 2 -and $counted.WithCommand -eq 0 -and $counted.WithHelper -eq 0 -and $counted.Candidates.Count -eq 0 -and -not (Test-TreeRead $counted)
}

# T279: a test that is no module's (`tools.*`, `build.*`, `schemac`, the lint and the two checks) has
# no test target to carry an edge, so what it starts is declared where it is registered
# (engine_test_starts, cmake/EngineTestReach.cmake) and written into modules.json's `tests`, a row a
# test in a module row's shape. The build list takes a selected test's starts from it (-Tests,
# -Filter), and the tree check reads these tests too:
#   - a built target such a test's command names is one it declares, or a host tool (modules.json's
#     `host_tools`: every target that compiles a schema or a shader is ordered behind them, so a
#     build that made an app has made them, and a build for a tools test makes every app);
#   - a test whose command is handed the build tree itself, or its `bin`, runs what its script finds
#     there, which no command line shows, so it must have a row, with no start if it starts nothing;
#   - a start a row declares is one the command still names (a row of a test handed the tree is
#     taken at its word), and a row is a test of the tree: otherwise the row is stale.
# Read-OtherTests reads a listing (-Modules: the module names, whose tests it leaves to
# Read-TreeTests); Test-OtherTests judges it against the rows (-Declared: test name to its starts)
# with ninja's query for the aliases (-Files; $null in a fixture with none), and returns the
# failures, each naming its test.
function Read-OtherTests([string]$Listing, $Modules, [string[]]$Targets, [string]$BuildDir) {
  $named = New-Object System.Collections.Generic.List[object]
  $names = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
  $others = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
  $handed = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
  $count = 0; $withCommand = 0
  $tree = ($BuildDir -replace '\\', '/').TrimEnd('/')
  if ($Listing -and $Listing.Trim()) {
    foreach ($test in @(($Listing | ConvertFrom-Json).tests)) {
      if (-not $test) { continue }
      $name = [string]$test.name
      [void]$names.Add($name)
      $module = if ($name -match '^bench\.(.+)$') { $Matches[1] } else { ($name -split '\.')[0] }
      if ($Modules.ContainsKey($module)) { continue }
      $count++
      [void]$others.Add($name)
      $words = @($test.command | Where-Object { $_ })
      if ($words.Count -gt 0) { $withCommand++ }
      foreach ($word in $words) {
        $path = ("$word" -replace '\\', '/').TrimEnd('/')
        if ($path -match '^-{1,2}[A-Za-z0-9_.-]+=(.+)$') { $path = $Matches[1].TrimEnd('/') }
        if (-not $tree) { continue }
        if ($path.Equals($tree, [StringComparison]::OrdinalIgnoreCase) -or $path.Equals("$tree/bin", [StringComparison]::OrdinalIgnoreCase)) { [void]$handed.Add($name) }
        # An app's alias on Windows keeps its `.exe`, which Get-TestHelperTargets strips: `engine-view.exe`
        # is looked up as it is written, unless the bare name is a target and is found that way.
        $leaf = $path.Substring($path.LastIndexOf('/') + 1)
        if ($path.StartsWith("$tree/", [StringComparison]::OrdinalIgnoreCase) -and $leaf -match '(?i)^(.+)\.exe$' -and
            $Targets -ccontains $leaf -and $Targets -cnotcontains $Matches[1]) {
          $named.Add([pscustomobject]@{ Test = $name; Helper = $leaf })
        }
      }
      $one = @{ kind = 'ctestInfo'; tests = @($test) } | ConvertTo-Json -Depth 32
      foreach ($helper in @(Get-TestHelperTargets -Json $one -Filter $null -Available $Targets -BuildDir $BuildDir)) {
        $named.Add([pscustomobject]@{ Test = $name; Helper = $helper })
      }
    }
  }
  return [pscustomobject]@{ Read = $count; WithCommand = $withCommand; Named = $named; Handed = $handed; Names = $names; Others = $others }
}
function Test-OtherTests($Counted, $Declared, [string[]]$HostTools, $Files) {
  $failures = New-Object System.Collections.Generic.List[string]
  $same = { param([string]$helper, $own) $own -contains $helper -or ($null -ne $Files -and (Test-SameTarget $Files $helper $own)) }
  foreach ($n in $Counted.Named) {
    $own = @(if ($Declared.ContainsKey($n.Test)) { $Declared[$n.Test] }) + @($HostTools)
    if (-not (& $same $n.Helper $own)) {
      $failures.Add("$($n.Test) runs $($n.Helper), which it does not declare (engine_test_starts where the test is registered) and which is no host tool")
    }
  }
  foreach ($test in @($Counted.Handed | Sort-Object)) {
    if (-not $Declared.ContainsKey($test)) {
      $failures.Add("$test is handed the build tree and declares nothing: engine_test_starts($test [<target>...]) where it is registered, with no target if it starts none")
    }
  }
  foreach ($test in @($Declared.Keys | Sort-Object)) {
    if (-not $Counted.Names.Contains($test)) { $failures.Add("modules.json declares what $test starts, and the tree has no test of that name: a stale declaration"); continue }
    if (-not $Counted.Others.Contains($test)) { $failures.Add("modules.json declares what $test starts, and it is a module's test: its starts are its test target's (add_dependencies)"); continue }
    if ($Counted.Handed.Contains($test)) { continue }
    $helpers = @($Counted.Named | Where-Object { $_.Test -ceq $test } | ForEach-Object { $_.Helper })
    foreach ($start in @($Declared[$test])) {
      if (@($helpers | Where-Object { & $same $_ @($start) }).Count -eq 0) {
        $failures.Add("$test declares that it starts $start, which its command does not name: a stale declaration")
      }
    }
  }
  return , $failures
}
function Declared([hashtable]$rows) {
  $d = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::Ordinal)
  foreach ($k in $rows.Keys) { $d[[string]$k] = @($rows[$k]) }
  return , $d
}
function TestRows([hashtable]$rows) {
  @($rows.Keys | Sort-Object | ForEach-Object { [pscustomobject]@{ name = $_; test_reach = [pscustomobject]@{ starts = @($rows[$_]) } } })
}

$otherTargets = @('engine_gfx', 'engine_gfx_tests', 'engine_engine_view', 'engine-view', 'engine_game_walk', 'engine_schemac', 'engine_schemac_tests',
                  'engine_shader_meter', 'shader-meter')
$otherRows = @{ 'schemac' = @('engine_schemac_tests'); 'tools.game_sdk' = @('engine_engine_view', 'engine_game_walk'); 'tools.affected' = @() }
$t = Get-AffectedTargets -Modules @('gfx') -Available $otherTargets -Tests (TestRows $otherRows) -Filter '^(gfx|tools\.game_sdk|lint\.banned_patterns)(\.|$)'
Test-That 'a selected test that is no module''s brings the targets it declares, and one not selected brings none (T279)' {
  ($t -join ',') -eq 'engine_engine_view,engine_game_walk,engine_gfx,engine_gfx_tests'
}
Test-That 'everything selected takes every declared start the tree has; no rows, or rows with no starts, add nothing (T279)' {
  ((Get-AffectedTargets -Available $otherTargets -Tests (TestRows $otherRows) -Filter $null) -join ',') -eq 'engine_engine_view,engine_game_walk,engine_schemac_tests' -and
  ((Get-AffectedTargets -Available @('engine_engine_view') -Tests (TestRows $otherRows) -Filter $null) -join ',') -eq 'engine_engine_view' -and
  (Get-AffectedTargets -Available $otherTargets -Tests @() -Filter $null).Count -eq 0 -and
  (Get-AffectedTargets -Available $otherTargets -Tests $null -Filter $null).Count -eq 0 -and
  (Get-AffectedTargets -Available $otherTargets -Tests @([pscustomobject]@{ name = 'tools.x' }) -Filter $null).Count -eq 0
}
$otherListing = @{ kind = 'ctestInfo'; tests = @(
  @{ name = 'gfx'; command = @('X:/b/bin/engine_gfx_tests.exe') },
  @{ name = 'schemac'; command = @('X:/b/tools/schemac/engine_schemac_tests.exe') },
  @{ name = 'tools.shader_costs'; command = @('cmake', '-DSELF_TEST=ON', '-DWORK=X:/b/Testing/Temporary', '-DMETER=X:/b/tools/shader_meter/engine_shader_meter.exe', '-P', 'X:/s/cmake/Check.cmake') },
  @{ name = 'tools.game_sdk'; command = @('pwsh', '-File', 'X:/s/tools/export-game-sdk.Tests.ps1', '-BuildDir', 'x:\B\') },
  @{ name = 'tools.affected'; command = @('pwsh', '-File', 'X:/s/tools/affected.Tests.ps1', '-BuildDir', 'X:/b', '-NinjaExe', 'ninja') },
  @{ name = 'build.shader_pool'; command = @('cmake', '-DBINARY_DIR=X:/b', '-P', 'X:/s/cmake/Check.cmake') },
  @{ name = 'tools.lint'; command = @('pwsh', '-File', 'X:/s/tools/lint.Tests.ps1') }) } | ConvertTo-Json -Depth 6
$otherHost = @('engine_schemac', 'engine_shader_meter')
$otherRead = Read-OtherTests -Listing $otherListing -Modules $cannedOwn -Targets $otherTargets -BuildDir 'X:/b'
Test-That 'the tree check reads the tests that are no module''s: each with a command, the targets named (through -D<NAME>=), and which are handed the tree (T279)' {
  $otherRead.Read -eq 6 -and $otherRead.WithCommand -eq 6 -and
  ((@($otherRead.Named | ForEach-Object { "$($_.Test)>$($_.Helper)" }) | Sort-Object) -join ',') -eq 'schemac>engine_schemac_tests,tools.shader_costs>engine_shader_meter' -and
  ((@($otherRead.Handed) | Sort-Object) -join ',') -eq 'build.shader_pool,tools.affected,tools.game_sdk'
}
$otherFull = Declared (@{ 'build.shader_pool' = @() } + $otherRows)
Test-That 'declared starts, a host tool run undeclared and a row with no start for a test handed the tree all pass (T279)' {
  (Test-OtherTests $otherRead $otherFull $otherHost $null).Count -eq 0
}
$f = Test-OtherTests $otherRead (Declared @{ 'build.shader_pool' = @(); 'tools.game_sdk' = @(); 'tools.affected' = @() }) $otherHost $null
Test-That 'a test whose command runs a built target it does not declare fails by the test''s name (T279)' {
  $f.Count -eq 1 -and $f[0] -match '^schemac runs engine_schemac_tests, which it does not declare'
}
$f = Test-OtherTests $otherRead $otherFull @('engine_schemac') $null
Test-That 'and so does one that runs what is no host tool of this tree (T279)' { $f.Count -eq 1 -and $f[0] -match '^tools\.shader_costs runs engine_shader_meter' }
$f = Test-OtherTests $otherRead (Declared @{ 'schemac' = @('engine_schemac_tests'); 'tools.affected' = @() }) $otherHost $null
Test-That 'a test handed the build tree with no row fails by its name, each one (T279)' {
  $f.Count -eq 2 -and $f[0] -match '^build\.shader_pool is handed the build tree and declares nothing' -and $f[1] -match '^tools\.game_sdk is handed the build tree'
}
$otherMoved = $otherListing -replace 'X:/b/tools/schemac/engine_schemac_tests\.exe', 'X:/elsewhere/schemac_tests.exe'
$f = Test-OtherTests (Read-OtherTests -Listing $otherMoved -Modules $cannedOwn -Targets $otherTargets -BuildDir 'X:/b') $otherFull $otherHost $null
Test-That 'a declared start taken out of the command fails as stale, by the test''s name and the start''s (T279)' {
  $f.Count -eq 1 -and $f[0] -match '^schemac declares that it starts engine_schemac_tests, which its command does not name: a stale declaration'
}
$f = Test-OtherTests $otherRead (Declared (@{ 'build.shader_pool' = @(); 'tools.gone' = @('engine_engine_view'); 'gfx' = @('engine_engine_view') } + $otherRows)) $otherHost $null
Test-That 'a row for a test the tree does not have is stale, and a row for a module''s test is refused (T279)' {
  $f.Count -eq 2 -and (@($f | Where-Object { $_ -match 'what tools\.gone starts, and the tree has no test of that name' }).Count -eq 1) -and
  (@($f | Where-Object { $_ -match 'what gfx starts, and it is a module''s test' }).Count -eq 1)
}
# An app's file is its OUTPUT name, which on Linux is a phony alias of its own: the same target by
# ninja's query, for a start declared and for a host tool.
$otherAlias = @{ kind = 'ctestInfo'; tests = @(
  @{ name = 'tools.view'; command = @('pwsh', '-File', 'X:/s/tools/view.Tests.ps1', '-View', 'X:/b/bin/engine-view') },
  @{ name = 'tools.shader_costs'; command = @('cmake', '-DMETER=X:/b/tools/shader_meter/shader-meter', '-P', 'X:/s/cmake/Check.cmake') }) } | ConvertTo-Json -Depth 6
$otherAliasFiles = ConvertFrom-NinjaQuery -Lines @(
  'engine-view:', '  input: phony', '    bin/engine-view', '  outputs:', 'engine_engine_view:', '  input: phony', '    bin/engine-view', '  outputs:',
  'shader-meter:', '  input: phony', '    tools/shader_meter/shader-meter', '  outputs:',
  'engine_shader_meter:', '  input: phony', '    tools/shader_meter/shader-meter', '  outputs:')
$otherAliasRead = Read-OtherTests -Listing $otherAlias -Modules $cannedOwn -Targets $otherTargets -BuildDir 'X:/b'
Test-That 'a command that names a start or a host tool by its file''s alias names that target, and without the row it is a stray (T279)' {
  (Test-OtherTests $otherAliasRead (Declared @{ 'tools.view' = @('engine_engine_view') }) $otherHost $otherAliasFiles).Count -eq 0 -and
  ((Test-OtherTests $otherAliasRead (Declared @{}) $otherHost $otherAliasFiles) -join '|') -match '^tools\.view runs engine-view, which it does not declare[^|]*$'
}
# On Windows the alias is the file's name whole, `.exe` with it, and there is no bare one.
$otherExeTargets = @('engine_gfx', 'engine_engine_view', 'engine-view.exe', 'engine_shader_meter', 'shader-meter.exe', 'engine_schemac_tests', 'engine_schemac_tests.exe')
$otherExe = @{ kind = 'ctestInfo'; tests = @(
  @{ name = 'tools.view'; command = @('pwsh', '-File', 'X:/s/tools/view.Tests.ps1', '-View', 'x:\B\bin\engine-view.exe') },
  @{ name = 'tools.far'; command = @('X:/elsewhere/engine-view.exe') },
  @{ name = 'tools.bin'; command = @('pwsh', '-File', 'X:/s/tools/bin.Tests.ps1', '-Bin', 'X:/b/bin') },
  @{ name = 'schemac'; command = @('X:/b/tools/schemac/engine_schemac_tests.exe') },
  @{ name = 'tools.shader_costs'; command = @('cmake', '-DMETER=X:/b/tools/shader_meter/shader-meter.exe', '-P', 'X:/s/cmake/Check.cmake') }) } | ConvertTo-Json -Depth 6
$otherExeFiles = ConvertFrom-NinjaQuery -Lines @(
  'engine-view.exe:', '  input: phony', '    bin/engine-view.exe', '  outputs:', 'engine_engine_view:', '  input: phony', '    bin/engine-view.exe', '  outputs:',
  'shader-meter.exe:', '  input: phony', '    tools/shader_meter/shader-meter.exe', '  outputs:',
  'engine_shader_meter:', '  input: phony', '    tools/shader_meter/shader-meter.exe', '  outputs:')
$otherExeRead = Read-OtherTests -Listing $otherExe -Modules $cannedOwn -Targets $otherExeTargets -BuildDir 'X:/b'
Test-That 'on Windows an app or a host tool named by its file is found by the alias that keeps the .exe, once, and only under the tree (T279)' {
  ((@($otherExeRead.Named | ForEach-Object { "$($_.Test)>$($_.Helper)" }) | Sort-Object) -join ',') -eq 'schemac>engine_schemac_tests,tools.shader_costs>shader-meter.exe,tools.view>engine-view.exe'
}
Test-That 'there too the declared start passes, and without its row it is a stray (T279)' {
  (Test-OtherTests $otherExeRead (Declared @{ 'tools.view' = @('engine_engine_view'); 'tools.bin' = @(); 'schemac' = @('engine_schemac_tests') }) $otherHost $otherExeFiles).Count -eq 0 -and
  ((Test-OtherTests $otherExeRead (Declared @{ 'tools.bin' = @(); 'schemac' = @('engine_schemac_tests') }) $otherHost $otherExeFiles) -join '|') -match '^tools\.view runs engine-view\.exe, which it does not declare[^|]*$'
}
Test-That 'a test handed the tree''s bin is handed the tree: no row fails by its name (T279)' {
  ((@($otherExeRead.Handed) | Sort-Object) -join ',') -eq 'tools.bin' -and
  ((Test-OtherTests $otherExeRead (Declared @{ 'tools.view' = @('engine_engine_view'); 'schemac' = @('engine_schemac_tests') }) $otherHost $otherExeFiles) -join '|') -match '^tools\.bin is handed the build tree and declares nothing[^|]*$'
}

# The configured tree (T264): the fixture above holds the rule, and this holds the declarations.
# Every target a test named `<m>`, `<m>.<part>` or `bench.<m>` runs, read from the tree's CTest
# files (Get-CTestCommands: CTest's own listing leaves out an executable not built yet), is `<m>`'s
# library, archive, tests or bench, or is in `<m>`'s `test_reach.starts`: so a module test that runs
# an executable of its own with no add_dependencies on its test target (platform.error_mode before
# T264) fails here, by name. A test that is no module's is read beside them (T279, above): schemac,
# tools.*, build.*, the lint, the docs and structure checks, each against its row of modules.json's
# `tests`. Skipped, and saying so, only when no tree is named; a tree named and not ready is a
# failure that says which part is missing.
Write-Host 'the configured tree: what each module''s tests run is its own or a start it declares'
if (-not $BuildDir) {
  Write-Host '  skipped: no configured tree named (-BuildDir, -NinjaExe; CTest passes its own)'
} else {
  $treeMissing = @(
    if (-not ($NinjaExe -and ((Split-Path -Leaf $NinjaExe) -match '(?i)^ninja(\.exe)?$'))) { "-NinjaExe is not ninja ('$NinjaExe')" }
    if (-not (Test-Path -LiteralPath (Join-Path $BuildDir 'modules.json'))) { 'the tree has no modules.json' }
    if (-not (Test-Path -LiteralPath (Join-Path $BuildDir 'CTestTestfile.cmake'))) { 'the tree has no CTestTestfile.cmake' })
  foreach ($treeWhy in $treeMissing) { Write-Host "       $treeWhy" }
  Test-That 'the tree named is a configured Ninja tree' { $treeMissing.Count -eq 0 }
}
if ($BuildDir -and $treeMissing.Count -eq 0) {
  $tree = Get-Content -LiteralPath (Join-Path $BuildDir 'modules.json') -Raw | ConvertFrom-Json
  $treeListing = Get-CTestCommands -BuildDir $BuildDir
  $listingCode = if ($treeListing -match '"name"') { 0 } else { 1 }
  $treeTargets = @(ConvertFrom-NinjaTargets -Lines @(& $NinjaExe -C $BuildDir -t targets all 2>$null))
  $ninjaCode = $LASTEXITCODE
  Test-That 'the tree''s CTest files list its tests and ninja its targets' { $listingCode -eq 0 -and $ninjaCode -eq 0 -and $treeTargets.Count -gt 0 }
  $own = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::Ordinal)
  foreach ($treeRow in @($tree.modules)) {
    $treeSet = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
    foreach ($treeTarget in @("engine_$($treeRow.name)", "engine_$($treeRow.name)_impl", "engine_$($treeRow.name)_tests", "engine_$($treeRow.name)_bench")) { [void]$treeSet.Add($treeTarget) }
    $treeStarts = $treeRow.test_reach.PSObject.Properties['starts']
    if ($treeStarts) { foreach ($treeStart in @($treeStarts.Value)) { if ($treeStart) { [void]$treeSet.Add([string]$treeStart) } } }
    $own[[string]$treeRow.name] = $treeSet
  }
  $strays = New-Object System.Collections.Generic.List[string]
  $treeRead = Read-TreeTests -Listing $(if ($listingCode -eq 0) { $treeListing } else { '' }) -Own $own -Targets $treeTargets -BuildDir $BuildDir
  $treeCandidates = $treeRead.Candidates
  $read = $treeRead.Read
  # A name that is not a target's own may be a phony alias Ninja writes for a target's file (on
  # Linux an app's OUTPUT name, `engine-host`, for engine_engine_host's bin/engine-host): it is the
  # same target when ninja's query gives it the same file as one of the module's own or its starts
  # (Test-SameTarget). Asked of ninja once, for the candidates and their modules' targets only; a
  # query that fails is a failure of its own, not an empty answer.
  if ($treeCandidates.Count -gt 0) {
    $treeAsk = New-Object System.Collections.Generic.SortedSet[string] ([StringComparer]::Ordinal)
    $treeHave = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
    foreach ($treeName in $treeTargets) { [void]$treeHave.Add($treeName) }
    foreach ($treeC in $treeCandidates) {
      [void]$treeAsk.Add($treeC.Helper)
      foreach ($treeO in $own[$treeC.Module]) { if ($treeHave.Contains($treeO)) { [void]$treeAsk.Add($treeO) } }
    }
    $treeFiles = ConvertFrom-NinjaQuery -Lines @(& $NinjaExe -C $BuildDir -t query @($treeAsk) 2>$null)
    $queryCode = $LASTEXITCODE
    Test-That "ninja's query answers for the $($treeAsk.Count) names it was asked" { $queryCode -eq 0 }
    foreach ($treeC in $treeCandidates) {
      if (-not (Test-SameTarget $treeFiles $treeC.Helper $own[$treeC.Module])) {
        $strays.Add("$($treeC.Test) runs $($treeC.Helper), which is not $($treeC.Module)'s own target and not in its test_reach.starts")
      }
    }
  }
  foreach ($stray in $strays) { Write-Host "       $stray" }
  Test-That "every target the tree's $read module tests ($($treeRead.WithCommand) with a command, $($treeRead.WithHelper) naming a target) run is the module's own or a start it declares" {
    (Test-TreeRead $treeRead) -and $strays.Count -eq 0
  }

  # The tests that are no module's (T279), against modules.json's `tests` and `host_tools`.
  $treeDeclared = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::Ordinal)
  $treeHasRows = [bool]$tree.PSObject.Properties['tests'] -and [bool]$tree.PSObject.Properties['host_tools']
  if ($treeHasRows) {
    foreach ($treeTest in @($tree.tests)) { if ($treeTest -and $treeTest.name) { $treeDeclared[[string]$treeTest.name] = @($treeTest.test_reach.starts | Where-Object { $_ }) } }
  }
  $treeHost = @(if ($treeHasRows) { $tree.host_tools | Where-Object { $_ } })
  Test-That 'modules.json holds the rows of the tests that are no module''s and the host tools (configured since T279)' { $treeHasRows }
  $otherTree = Read-OtherTests -Listing $(if ($listingCode -eq 0) { $treeListing } else { '' }) -Modules $own -Targets $treeTargets -BuildDir $BuildDir
  $otherFiles = $null
  $otherAsk = New-Object System.Collections.Generic.SortedSet[string] ([StringComparer]::Ordinal)
  $otherHave = New-Object System.Collections.Generic.HashSet[string] ([StringComparer]::Ordinal)
  foreach ($treeName in $treeTargets) { [void]$otherHave.Add($treeName) }
  foreach ($otherNamed in $otherTree.Named) {
    [void]$otherAsk.Add($otherNamed.Helper)
    foreach ($otherOwn in @(if ($treeDeclared.ContainsKey($otherNamed.Test)) { $treeDeclared[$otherNamed.Test] }) + $treeHost) {
      if ($otherHave.Contains([string]$otherOwn)) { [void]$otherAsk.Add([string]$otherOwn) }
    }
  }
  if ($otherAsk.Count -gt 0) {
    $otherFiles = ConvertFrom-NinjaQuery -Lines @(& $NinjaExe -C $BuildDir -t query @($otherAsk) 2>$null)
    $otherQueryCode = $LASTEXITCODE
    Test-That "ninja's query answers for the $($otherAsk.Count) names the other tests' commands and rows gave it" { $otherQueryCode -eq 0 }
  }
  $otherFailures = Test-OtherTests $otherTree $treeDeclared $treeHost $otherFiles
  foreach ($otherFailure in $otherFailures) { Write-Host "       $otherFailure" }
  Test-That "every target the tree's $($otherTree.Read) tests that are no module's ($($otherTree.WithCommand) with a command, $($otherTree.Named.Count) target(s) named, $($otherTree.Handed.Count) handed the tree, $($treeDeclared.Count) declaring) run is one each declares or a host tool" {
    $otherTree.Read -gt 0 -and $otherTree.WithCommand -eq $otherTree.Read -and $otherFailures.Count -eq 0
  }
}

# Never too little: whatever a module's tests reach, a change there selects them.
foreach ($m in $edgeModules) {
  $r = Edges @("$($m.path)/src/x.cpp")
  $missing = @($edgeModules | Where-Object { ($_.test_reach.modules -contains $m.name) -and -not ($r.Modules -contains $_.name) })
  Test-That "a change in $($m.name) selects every module whose tests reach it" { $missing.Count -eq 0 }
}

$r = Edges @('tests/support/test_main.cpp')
Test-That 'a source the test targets compile from outside every module reaches the tests that compile it' { -not $r.All -and $r.Modules.Count -eq $edgeModules.Count }
$r = Edges @('apps/tests/host_tests.cpp')
Test-That 'a shared test file reaches only the tests built from it' { ($r.Modules -join ',') -eq 'engine_view' }
$r = Edges @('game/walk/src/level.cpp')
Test-That 'a game module''s directory reaches the tests that start it, though no module holds it' { ($r.Modules -join ',') -eq 'engine_cli,engine_view' -and @($r.Notes).Count -eq 0 }
$r = Edges @('tests/support/test_temp_dir.cpp')
Test-That 'a support source no test target lists still selects everything' { $r.All }
$r = Edges @('apps/engine_shell/index.html')
Test-That 'a directory under a layer that no module holds and no target reaches selects everything (a glob''s copy)' { $r.All }
$r = Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('domain/ruins/src/blocks.cpp') -Disabled @('RUINS')
Test-That 'unless the preset switched off a capability of that name, which it says' {
  -not $r.All -and $r.Modules.Count -eq 0 -and @($r.Notes | Where-Object { $_ -match 'not in this preset' }).Count -eq 1
}

$r = Edges @('tests/support/tile_fixture.h') @((Ref 'includes' 'tests/support/tile_fixture.h' 'systems/renderer/tests/tile_tests.cpp'),
                                               (Ref 'includes' 'tests/support/tile_fixture.h' 'tests/support/other_fixture.h'))
Test-That 'a support header reaches the tests that include it, and only them' { ($r.Modules -join ',') -eq 'renderer' -and -not $r.All }
$r = Edges @('tests/support/tile_fixture.h') @((Ref 'includes' 'tests/support/tile_fixture.h' 'domain/gfx/include/domain/gfx/x.h'))
Test-That 'one a module''s own header includes is a change to the module' { ($r.Modules -join ',') -eq 'engine_cli,engine_view,gfx,renderer' }
$r = Edges @('tests/support/tile_fixture.h') @((Ref 'includes' 'tests/support/tile_fixture.h' 'shared/odd.cpp'))
Test-That 'one a file no module holds includes selects everything' { $r.All }
$r = Edges @('tests/support/tile_fixture.h')
Test-That 'one nothing includes selects no module' { -not $r.All -and $r.Modules.Count -eq 0 }

$scenes = @((Ref 'reads' 'content/test-scenes' 'systems/renderer/tests/scene_tests.cpp'),
            (Ref 'reads' 'content/flora' 'domain/physics/tests/tree_tests.cpp'),
            (Ref 'refers' 'content/flora' 'content/test-scenes/forest/scene.json'),
            (Ref 'reads' 'content/test-scenes' 'tools/frame-budget.ps1'))
$r = Edges @('content/test-scenes/forest/scene.json') $scenes
Test-That 'a scene reaches the tests whose files name its directory, and the tools that do' { ($r.Modules -join ',') -eq 'renderer' -and $r.Tools -and -not $r.All }
$r = Edges @('content/flora/oak.flora.json') $scenes
Test-That 'a file a scene refers to reaches the scene''s readers too' { ($r.Modules -join ',') -eq 'physics,renderer' }
$r = Edges @('content/flora/oak.flora.json') ($scenes + (Ref 'reads' 'content/*' 'domain/gfx/src/materials.cpp'))
Test-That 'a path built from pieces reads every directory, and its module is changed' { ($r.Modules -join ',') -eq 'engine_cli,engine_view,gfx,physics,renderer' }
$r = Edges @('content/flora/oak.flora.json') ($scenes + (Ref 'reads' 'content/flora' 'domain/gfx/tests/flora_reference.h'))
Test-That 'a test header that names it is a change to its module (another module''s tests may include it)' { $r.Modules -contains 'engine_view' -and $r.Modules -contains 'gfx' }
$r = Edges @('content/flora/oak.flora.json') ($scenes + (Ref 'reads' 'content/flora' 'scripts/loose.ps1'))
Test-That 'a reader no module holds selects everything' { $r.All }
$r = Edges @('content/README.txt')
Test-That 'a file at the top of content/ selects everything' { $r.All }
$r = Edges @('content/wetland/fen.json') $scenes
Test-That 'a content directory nothing names selects no module' { -not $r.All -and $r.Modules.Count -eq 0 }

$r = Edges @('tools/gpu-lock.ps1') @((Ref 'reads' 'tools' 'foundation/io/tests/lock_tests.cpp'))
Test-That 'a script reaches the tools tests and the modules whose tests run a script' { $r.Tools -and ($r.Modules -join ',') -eq 'io' }
$r = Edges @('templates/game-repo/CMakeLists.txt')
Test-That 'the game templates reach the tools tests and no module' { $r.Tools -and $r.Modules.Count -eq 0 -and -not $r.All }

# A module's test and bench files are compiled into its own executables (roadmap T183; the gate of
# 2026-11-18 ran fifteen modules' tests for three test sources of the renderer).
$r = Edges @('systems/renderer/tests/frame_tests.cpp', 'systems/renderer/tests/data/frame.json')
Test-That 'a module''s test source selects that module''s tests alone' { ($r.Modules -join ',') -eq 'renderer' -and @($r.Changed).Count -eq 0 -and -not $r.All }
$r = Edges @('domain/physics/bench/solver_bench.cpp')
Test-That 'a bench source too, its smoke run included' { ($r.Modules -join ',') -eq 'physics' -and (Runs $r 'bench.physics') -and -not (Runs $r 'cloth') }
$r = Edges @('domain/gfx/tests/water_reference.h') @((Ref 'includes' 'domain/gfx/tests/water_reference.h' 'domain/gfx/tests/water_tests.cpp'),
                                                     (Ref 'includes' 'domain/gfx/tests/water_reference.h' 'systems/cloth/tests/cloth_water_tests.cpp'))
Test-That 'a test header selects the tests of every module whose tests include it, and no more' { ($r.Modules -join ',') -eq 'cloth,cloth_schemas,gfx' -and -not $r.All }
$r = Edges @('domain/gfx/tests/water_reference.h') @((Ref 'includes' 'domain/gfx/tests/water_reference.h' 'domain/physics/src/odd.cpp'))
Test-That 'a test header a module''s own source includes is a change to that module' { ($r.Modules -join ',') -eq 'cloth,gfx,physics' }
$r = Edges @('domain/gfx/tests/water_reference.h') @((Ref 'includes' 'domain/gfx/tests/water_reference.h' 'shared/odd.cpp'))
Test-That 'one a file no module holds includes selects everything' { $r.All }
$r = Edges @('systems/renderer/tests/shaders/fill.slang')
Test-That 'a test shader keeps the shader rule: a change to its module' { ($r.Modules -join ',') -eq 'engine_cli,engine_view,renderer' }
$r = Edges @('systems/renderer/tests/frame_tests.cpp', 'domain/sky/src/earth.cpp')
Test-That 'a test source beside a source of another module adds nothing to that module''s reach' { ($r.Modules -join ',') -eq 'engine_cli,engine_view,renderer,sky' }

# T238 (batch 77's first gate): a new engine-view case wrote a scene with a sky, the minimal
# engine-view refuses such a scene, and the gate's minimal suite was the first to run it. A change
# to engine-view's own cases, or to what they read, is owed them in msvc-minimal too (OffCases);
# a change that only reaches them through what they link is not.
$r = Edges @('apps/engine_view/tests/sky_view_tests.cpp')
Test-That 'an engine-view case that changed is owed in the minimal preset too (T238)' { (@($r.OffCases) -join ',') -eq 'engine_view' -and ($r.Modules -join ',') -eq 'engine_view' }
$r = Edges @('apps/engine_view/tests/view_process.h') @((Ref 'includes' 'apps/engine_view/tests/view_process.h' 'apps/engine_view/tests/sky_view_tests.cpp'))
Test-That 'and so is a test header of its own (T238)' { (@($r.OffCases) -join ',') -eq 'engine_view' }
$r = Edges @('content/test-scenes/sky/scene.json') @((Ref 'reads' 'content/test-scenes' 'apps/engine_view/tests/sky_view_tests.cpp'))
Test-That 'and a scene its cases read (T238)' { (@($r.OffCases) -join ',') -eq 'engine_view' }
$r = Edges @('apps/engine_view/tests/sky_view_tests.cpp', 'CMakeLists.txt')
Test-That 'and when everything is selected it is still owed: the minimal suite is another preset (T238)' { $r.All -and (@($r.OffCases) -join ',') -eq 'engine_view' }
foreach ($path in 'apps/engine_view/main.cpp', 'systems/renderer/src/frame.cpp', 'systems/renderer/tests/frame_tests.cpp', 'apps/engine_cli/tests/cli_tests.cpp') {
  $r = Edges @($path)
  Test-That "$path owes nothing in the minimal preset: no engine-view case changed (T238)" { @($r.OffCases).Count -eq 0 }
}
$r = Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('apps/engine_view/tests/sky_view_tests.cpp') -Rule modules
Test-That 'the other rules carry the field, empty (T238)' {
  @($r.OffCases).Count -eq 0 -and @((Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('x') -Rule all).OffCases).Count -eq 0
}

# The tools' tests by the scripts each runs (roadmap T183): the commands as CTest holds them.
$ctestJson = @'
{"kind":"ctestInfo","version":{"major":1,"minor":0},"tests":[
 {"name":"tools.affected","command":["C:/pwsh.exe","-File","D:/src/tree/tools/affected.Tests.ps1"]},
 {"name":"tools.no_driver","command":["C:/pwsh.exe","-File","D:/SRC/tree/tools/no-driver.Tests.ps1"]},
 {"name":"tools.lint","command":["C:/pwsh.exe","-File","D:/src/tree/tools/lint.Tests.ps1"]},
 {"name":"tools.shader_cache","command":["C:/cmake.exe","-DMETER=D:/src/tree/build/bin/meter.exe","-P","D:/src/tree/cmake/ShaderCache.cmake"]},
 {"name":"mcp_bridge.mcp_check","command":["C:/pwsh.exe","-File","D:/src/tree/tools/mcp-check.ps1","-Mcp","D:/src/tree/build/bin/engine-mcp.exe"]},
 {"name":"physics","command":["D:/src/tree/build/bin/engine_physics_tests.exe"]},
 {"name":"disabled_one"}]}
'@
$toolMap = Get-ToolTests -Json $ctestJson -Root 'd:\src\tree'
Test-That 'Get-ToolTests maps a test to the tools/ files its command names, whatever the case of the root' {
  ($toolMap.Keys | Sort-Object) -join ',' -eq 'mcp_bridge.mcp_check,tools.affected,tools.lint,tools.no_driver' -and ($toolMap['tools.no_driver'] -join ',') -eq 'tools/no-driver.Tests.ps1'
}
Test-That 'and an empty listing is an empty map' { (Get-ToolTests -Json '' -Root 'd:\src\tree').Count -eq 0 }
function Tools([string[]]$changed, [object[]]$mentions = @()) {
  Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed $changed -Mentions $mentions -ToolTests $toolMap
}
$runsAffected = @((Ref 'runs' 'tools/lib/Affected.psm1' 'tools/affected.Tests.ps1'), (Ref 'runs' 'tools/lib/Affected.psm1' 'tools/dev.ps1'),
                  (Ref 'runs' 'tools/lib/Affected.psm1' 'tools/no-driver.Tests.ps1'))
$r = Tools @('tools/lib/Affected.psm1') $runsAffected
Test-That 'a module of tools/ selects the tests whose scripts name it, through the scripts that do' {
  (@($r.ToolTests) -join ',') -eq 'tools.affected,tools.no_driver' -and (Runs $r 'tools.affected') -and (Runs $r 'tools.no_driver') -and
  -not (Runs $r 'tools.lint') -and -not (Runs $r 'tools.shader_cache') -and $r.Tools -and $r.Apps.Count -gt 0 -and $r.Modules.Count -eq 0
}
$r = Tools @('tools/affected.Tests.ps1')
Test-That 'a test script selects its own test' { (@($r.ToolTests) -join ',') -eq 'tools.affected' -and -not (Runs $r 'tools.no_driver') }
$toolMap['tools.test_child'] = @('tools/test-child.Tests.ps1')
$r = Tools @('tools/affected.Tests.ps1')
$other = Tools @('tools/lib/Affected.psm1') $runsAffected
Test-That 'and tools.test_child, which reads every test script, where a script that is no test does not (T297)' {
  (@($r.ToolTests) -join ',') -eq 'tools.affected,tools.test_child' -and (Runs $r 'tools.test_child') -and @($other.ToolTests) -notcontains 'tools.test_child'
}
[void]$toolMap.Remove('tools.test_child')
$r = Tools @('tools/mcp-check.ps1')
Test-That 'a script a module''s test runs selects that test by its name' { (Runs $r 'mcp_bridge.mcp_check') -and -not (Runs $r 'mcp_bridge') -and -not (Runs $r 'tools.lint') }
$r = Tools @('tools/orphan.ps1')
Test-That 'a script no test runs selects no tools test, builds no app, and says so' {
  -not $r.Tools -and $r.Apps.Count -eq 0 -and -not (Runs $r 'tools.lint') -and @($r.Notes | Where-Object { $_ -match 'no test runs tools/orphan.ps1' }).Count -eq 1
}
$r = Tools @('tools/shader_meter/src/main.cpp')
Test-That 'a C++ tool under tools/ still runs every tools test' { (Runs $r 'tools.shader_cache') -and (Runs $r 'tools.lint') -and $r.Tools }
$r = Tools @('tools/gpu-lock.ps1') @((Ref 'reads' 'tools' 'foundation/io/tests/lock_tests.cpp'))
Test-That 'a module whose tests run a script from the tree is still reached' { ($r.Modules -join ',') -eq 'io' }
# T313 (batch 86's follow-up): a script reaches the modules whose files start it by its path, not
# every module that starts any script; a test script is its own test and nothing else.
$startsOther = @((Ref 'reads' 'tools/other.ps1' 'foundation/io/tests/lock_tests.cpp'), (Ref 'reads' 'tools/list/' 'systems/renderer/src/rpc.cpp'))
$r = Tools @('tools/gpu-lock.ps1') $startsOther
Test-That 'a module whose files start another script by its path, or name a directory of tools/ the change is not in, is not reached (T313)' {
  $r.Modules.Count -eq 0 -and @($r.Changed).Count -eq 0
}
$r = Tools @('tools/gpu-lock.ps1') @((Ref 'reads' 'tools/gpu-lock.ps1' 'foundation/io/tests/lock_tests.cpp'))
Test-That 'one whose tests start the changed script by its path is (T313)' { ($r.Modules -join ',') -eq 'io' -and @($r.Changed).Count -eq 0 }
$r = Tools @('tools/lib/GpuLock.psm1') @((Ref 'runs' 'tools/lib/GpuLock.psm1' 'tools/gpu-lock.ps1'), (Ref 'reads' 'tools/gpu-lock.ps1' 'foundation/io/tests/lock_tests.cpp'))
Test-That 'and one that starts a script which names the changed file, through the scripts that do (T313)' { ($r.Modules -join ',') -eq 'io' }
$r = Tools @('tools/ci/check.ps1') @((Ref 'reads' 'tools/ci/' 'foundation/io/tests/lock_tests.cpp'))
Test-That 'a line that names a directory of tools/ reaches what changed in it (T313)' { ($r.Modules -join ',') -eq 'io' }
$r = Tools @('tools/mcp-check.ps1') @((Ref 'reads' 'tools/mcp-check.ps1' 'foundation/io/CMakeLists.txt'))
Test-That 'a module''s CMakeLists that starts the script in a test reaches that module''s tests, not what links the module (T313)' {
  ($r.Modules -join ',') -eq 'io' -and @($r.Changed).Count -eq 0 -and (Runs $r 'mcp_bridge.mcp_check')
}
$r = Tools @('tools/mcp-check.ps1') @((Ref 'reads' 'tools/mcp-check.ps1' 'foundation/io/src/lock.cpp'))
Test-That 'one a module''s own source names is a change to the module, as before (T313)' { ($r.Changed -join ',') -eq 'io' -and $r.Modules -contains 'renderer' }
$r = Tools @('tools/affected.Tests.ps1') @((Ref 'reads' 'tools' 'foundation/io/tests/lock_tests.cpp'), (Ref 'reads' 'tools/affected.Tests.ps1' 'foundation/io/CMakeLists.txt'),
                                          (Ref 'runs' 'tools/affected.Tests.ps1' 'tools/no-driver.Tests.ps1'))
Test-That 'a test script is read as its own test: no module, not a module that names tools/ alone, not a test that names it (T313)' {
  (@($r.ToolTests) -join ',') -eq 'tools.affected' -and $r.Modules.Count -eq 0 -and -not (Runs $r 'tools.no_driver') -and -not (Runs $r 'tools.lint')
}

$r = Edges @('domain/gfx/shaders/brdf.slang') @((Ref 'slang' 'domain/gfx/shaders/brdf.slang' 'systems/cloth/shaders/cloth.slang'))
Test-That 'a shader another module''s shader includes is a change to that module too' { $r.Modules -contains 'cloth' -and $r.Modules -contains 'renderer' }

$r = Edges @('cmake/EngineCloth.cmake') @((Ref 'cmake' 'cmake/EngineCloth.cmake' 'systems/cloth/CMakeLists.txt'))
Test-That 'a helper of definitions alone reaches the modules whose CMakeLists call it' { ($r.Modules -join ',') -eq 'cloth,cloth_schemas' -and -not $r.All }
$r = Edges @('cmake/EngineCloth.cmake') @((Ref 'cmake' 'cmake/EngineCloth.cmake' 'cmake/EngineModule.cmake'))
Test-That 'one another helper calls selects everything' { $r.All }
$r = Edges @('cmake/EngineCloth.cmake') @((Ref 'cmake' 'cmake/EngineCloth.cmake' '*' 'does more than define functions (set)'))
Test-That 'one that does more than define selects everything, and says why' { $r.All -and $r.Reason -match 'does more than define' }
$r = Edges @('cmake/EngineCloth.cmake')
Test-That 'one nothing calls selects no module, and says so' { -not $r.All -and $r.Modules.Count -eq 0 -and @($r.Notes | Where-Object { $_ -match 'no CMakeLists calls' }).Count -eq 1 }
# An empty mention list may arrive as $null (dev.ps1's `@(Get-AffectedMentions ...)` of nothing
# through a parameter); it must not become one null record whose `.kind` fails.
$nullMentions = $null
try {
  $r = Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('cmake/EngineCloth.cmake') -Mentions $nullMentions
  $nullError = $null
} catch { $nullError = $_ }
Test-That 'a cmake/ helper with -Mentions $null selects without an error, as with none' {
  $null -eq $nullError -and -not $r.All -and $r.Modules.Count -eq 0
}
foreach ($path in 'CMakeLists.txt', 'CMakePresets.json', 'cmake/test-costs.txt', 'third_party/doctest/doctest.h', 'tools/schemac/main.cpp') {
  $r = Edges @($path)
  Test-That "$path still selects everything" { $r.All -and $r.Reason }
}

$r = Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('domain/sky/src/earth.cpp') -Rule modules
Test-That 'the rule `modules` is the module graph''s, edges or not' { $r.Modules -contains 'cloth' -and @($r.Notes | Where-Object { $_ -match 'sky is a capability' }).Count -eq 1 }
$r = Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('docs/x.md') -Rule all
Test-That 'the rule `all` selects everything' { $r.All -and $r.Reason -match 'all' }
$r = Affected @('domain/sky/src/earth.cpp')
Test-That 'a graph with no test edges falls back to the module graph''s rule, and says so' {
  $r.Modules -contains 'cloth' -and @($r.Notes | Where-Object { $_ -match 'no test edges' }).Count -eq 1
}

Write-Host 'reading a CMake helper'
$d = Get-CMakeDefinitions @('# a helper', 'include_guard(GLOBAL)', 'function(engine_cloth name)', '  string(REGEX MATCH "#[^)]*(" x "${name}")',
                            '  if(x)', '    message(STATUS "(")', '  endif()', 'endfunction()', 'macro(_engine_cloth_inner)', 'endmacro()')
Test-That 'definitions alone: their names, and nothing else run' { ($d.Names -join ',') -eq 'engine_cloth,_engine_cloth_inner' -and $null -eq $d.Other }
$d = Get-CMakeDefinitions @('set(ENGINE_CLOTH ON)', 'function(engine_cloth)', 'endfunction()')
Test-That 'a command at the top is named' { $d.Other -eq 'set' }
$d = Get-CMakeDefinitions @('function(engine_cloth)', '  if(x', 'endfunction()')
Test-That 'a block left open is not narrowed' { $d.Other }
$d = Get-CMakeDefinitions @('function(engine_cloth)', 'endfunction()', 'engine_cloth(', '  a)')
Test-That 'a call at the top over two lines is a command' { $d.Other -eq 'engine_cloth' }

Write-Host 'what a file of tools/ names in code (T314): Get-ToolCodePaths'
# A name counts where it stands as a path of the code, the way the closure reads it: at a word's
# end or before a separator. `$inPath` is that test, as Get-AffectedMentions writes it.
function Names([string[]]$words, [string]$name) {
  $e = [regex]::Escape($name)
  @($words | Where-Object { $_ -match "(^|[\\/])$e$|(^|[\\/])$e[\\/]" }).Count -gt 0
}
$ps = @(
  '<#', '.DESCRIPTION', '  The help names help.ps1, as remote-build.ps1 -Fetch does.', '#>',
  'param([string]$Root)',
  '# a comment names comment.ps1',
  'Import-Module (Join-Path $PSScriptRoot ''lib/Imported.psm1'') -Force',
  '$joined = Join-Path $PSScriptRoot ''joined.ps1''',
  '& $PSScriptRoot/bare.ps1 -x',
  '$expand = "$PSScriptRoot\back\slash.ps1"',
  '$nested = "$(Join-Path $Root ''nested.ps1'')/"',
  '$plan = @{ Script = ''tools/table.ps1''; Args = @(''-Host'', $h) }',
  'throw "no engine-view; build it first: tools/message.ps1 build -Preset $p"',
  'Test-That ''a tree is built by title.ps1 build'' { $true }',
  'Test-That ''first.ps1 build: read as a command line, a test too many'' { $true }',
  '$shell = @(''bash'', ''-lc'', ''tools/first.sh --files x && tools/second.sh; tools/third.sh'')',
  '$page = @"', 'A page names here.ps1 and & tools/here2.ps1', '"@',
  '$raises = Join-Path $PSScriptRoot ''structure-raises''',
  '$glob = "$PSScriptRoot/glob-dir/*.json"') -join "`n"
$w = Get-ToolCodePaths -Text $ps -Name 'tools/x.ps1'
Test-That 'PowerShell: an import, a Join-Path, a bare word, either slash, a nested string and a table''s value are paths' {
  (Names $w 'Imported.psm1') -and (Names $w 'joined.ps1') -and (Names $w 'bare.ps1') -and (Names $w 'slash.ps1') -and
  (Names $w 'nested.ps1') -and (Names $w 'table.ps1')
}
Test-That 'and a command line a shell runs names each command, at the start and after && and ;' {
  (Names $w 'first.sh') -and (Names $w 'second.sh') -and (Names $w 'third.sh')
}
Test-That 'so a sentence that starts with a name is read as one too: a test too many, never too few' { Names $w 'first.ps1' }
Test-That 'a directory read by its name is one, whole or before a separator' { (Names $w 'structure-raises') -and (Names $w 'glob-dir') }
Test-That 'a comment, a help block, a message, a test''s title and a here-string name nothing' {
  -not (Names $w 'help.ps1') -and -not (Names $w 'remote-build.ps1') -and -not (Names $w 'comment.ps1') -and
  -not (Names $w 'message.ps1') -and -not (Names $w 'title.ps1') -and -not (Names $w 'here.ps1') -and -not (Names $w 'here2.ps1')
}
Test-That 'a name a longer name ends with is not it' { -not (Names @('tools/my-dev.ps1', 'lib/NotRule.psm1') 'dev.ps1') -and -not (Names @('lib/NotRule.psm1') 'Rule.psm1') }
$w = Get-ToolCodePaths -Text '{"file": "tools/read.ps1", "tools/key.ps1": 1, "reason": "T303: tools/prose.ps1 names -Repeat", "list": ["tools/listed.ps1"]}' -Name 'tools/ceilings.json'
Test-That 'JSON: a key or a value that is a path, not one in a sentence' {
  (Names $w 'read.ps1') -and (Names $w 'key.ps1') -and (Names $w 'listed.ps1') -and -not (Names $w 'prose.ps1')
}
$w = Get-ToolCodePaths -Text "#!/bin/sh`n# runs tools/shcomment.ps1 one day`ndev=`"`$root/tools/dev.ps1`"`n" -Name 'tools/ci/smoke.sh'
Test-That 'sh: a word outside the comment' { (Names $w 'dev.ps1') -and -not (Names $w 'shcomment.ps1') }
$w = Get-ToolCodePaths -Text "@echo off`r`nrem runs remcomment.ps1`r`npowershell.exe -NoProfile -File `"%~dp0run-tests.ps1`" %*`r`n" -Name 'tools/bundle/run-tests.cmd'
Test-That 'cmd: the script beside it by %~dp0, and not a rem line' { (Names $w 'run-tests.ps1') -and -not (Names $w 'remcomment.ps1') }
Test-That 'an empty file names nothing' { (Get-ToolCodePaths -Text '' -Name 'tools/x.ps1').Count -eq 0 }

Write-Host 'finding the references: Get-AffectedMentions over a small repository'
# The one part that reads a tree: git grep over a repository written here, a unique directory under
# the system temp directory, removed at the end.
$repo = Join-Path ([IO.Path]::GetTempPath()) "engine-affected-$([guid]::NewGuid().ToString('N'))"
function Set-RepoFile([string]$rel, [string]$text) {
  $full = Join-Path $repo $rel
  New-Item -ItemType Directory -Force -Path (Split-Path $full) | Out-Null
  [IO.File]::WriteAllText($full, $text)
}
try {
  New-Item -ItemType Directory -Path $repo | Out-Null
  Set-RepoFile 'content/test-scenes/forest/scene.json' '{"tree": "../../flora/oak.flora.json"}'
  Set-RepoFile 'content/flora/oak.flora.json' '{}'
  Set-RepoFile 'content/flora/README.md' 'see content/test-scenes/forest'
  Set-RepoFile 'content/budgets/budgets.json' '{"scene": "content/test-scenes/forest/scene.json"}'
  Set-RepoFile 'systems/renderer/tests/scene_tests.cpp' "auto p = ENGINE_SOURCE_DIR `"/content/test-scenes/forest`";`n"
  Set-RepoFile 'domain/gfx/src/comment.cpp' "// reads content/flora one day`nint x;`n"
  Set-RepoFile 'domain/gfx/src/pieces.cpp' "auto p = join(root, `"content`");`nENGINE_LOG_CATEGORY_DEFINE(log_c, `"content`");`n"
  Set-RepoFile 'domain/gfx/src/log.cpp' "ENGINE_LOG_CATEGORY_DEFINE(log_c, `"content`");`n"
  Set-RepoFile 'foundation/io/tests/lock_tests.cpp' "auto s = ENGINE_SOURCE_DIR `"/tools/gpu-lock.ps1`";`n"
  Set-RepoFile 'tools/gpu-lock.ps1' "# tools/gpu-lock.ps1`n"
  Set-RepoFile 'domain/gfx/src/rpc.cpp' "auto m = `"tools/list`";`n"
  Set-RepoFile 'systems/renderer/tests/pieces_tests.cpp' "auto p = std::string(ENGINE_SOURCE_DIR) + `"/tools/`" + name;`n"
  Set-RepoFile 'tools/naming.Tests.ps1' "# rule.Tests.ps1 holds the rule`n"
  Set-RepoFile 'tests/support/tile_fixture.h' "#pragma once`n"
  Set-RepoFile 'tests/support/wrapper.h' "#include <tile_fixture.h>`n"
  Set-RepoFile 'systems/renderer/tests/tile_tests.cpp' "#include <wrapper.h>`n"
  Set-RepoFile 'domain/gfx/shaders/brdf.slang' "float f();`n"
  Set-RepoFile 'domain/gfx/shaders/material.slang' "#include `"brdf.slang`"`n"
  Set-RepoFile 'systems/cloth/shaders/cloth.slang' "#include `"../../../domain/gfx/shaders/material.slang`"`n"
  Set-RepoFile 'cmake/EngineCloth.cmake' "# a helper`nfunction(engine_cloth_setup name)`n  message(STATUS `"#(`")`nendfunction()`n"
  Set-RepoFile 'cmake/EngineGlobal.cmake' "set(ENGINE_GLOBAL ON)`nfunction(engine_global)`nendfunction()`n"
  Set-RepoFile 'CMakeLists.txt' "include(EngineCloth)`ninclude(EngineGlobal)`n"
  Set-RepoFile 'systems/cloth/CMakeLists.txt' "engine_cloth_setup(cloth) # EngineCloth`n"
  Set-RepoFile 'tools/lib/Rule.psm1' "function Get-Rule { }`n"
  Set-RepoFile 'tools/dev.ps1' "Import-Module (Join-Path `$PSScriptRoot 'lib/Rule.psm1')`nImport-Module (Join-Path `$PSScriptRoot 'lib/Ssh.psm1')`n"
  # T314: the shapes of the real tree round tools/remote-build.ps1. gate.ps1 runs it from a table
  # and runs dev.ps1; linux-build.Tests.ps1 joins its path; a module's comment and a script's help
  # name it and run nothing, and dev.ps1 imports that module; slot.ps1 names dev.ps1 in a comment
  # and a message. Under the rule before T314 the closure went remote-build -> Ssh.psm1 -> dev.ps1
  # -> slot.ps1 -> slot.Tests.ps1, and the help's test-costs.ps1 -> test-costs.Tests.ps1.
  Set-RepoFile 'tools/remote-build.ps1' "throw '-Filter is a -Test option: tools/remote-build.ps1 -Host <alias> -Test'`n"
  Set-RepoFile 'tools/gate.ps1' "`$legs = @(@{ Preset = 'linux-server'; Script = 'tools/remote-build.ps1' })`n& (Join-Path `$Root 'tools/dev.ps1') test`n"
  Set-RepoFile 'tools/gate.Tests.ps1' "& (Join-Path `$PSScriptRoot 'gate.ps1') -Root `$tree`n"
  Set-RepoFile 'tools/linux-build.Tests.ps1' "`$remote = Join-Path `$PSScriptRoot 'remote-build.ps1'`n"
  Set-RepoFile 'tools/lib/Ssh.psm1' "# The ssh options tools/remote-build.ps1 puts on every connection`nfunction Get-Ssh { }`n"
  Set-RepoFile 'tools/test-costs.ps1' "<#`n.DESCRIPTION`n  A log fetched with remote-build.ps1 -Fetch is read too.`n#>`nparam()`n"
  Set-RepoFile 'tools/test-costs.Tests.ps1' "& (Join-Path `$PSScriptRoot 'test-costs.ps1')`n"
  Set-RepoFile 'tools/slot.ps1' "# warm: tools/dev.ps1 build`nthrow 'build it first: tools/dev.ps1 build'`n"
  Set-RepoFile 'tools/slot.Tests.ps1' "& (Join-Path `$PSScriptRoot 'slot.ps1') list`n"
  Set-RepoFile 'tools/linux-build.ps1' "& docker run img bash -lc 'tools/docs-gate.sh --x && tools/docs-check.sh'`n"
  Set-RepoFile 'tools/docs-check.sh' "#!/bin/sh`n"
  Set-RepoFile 'tools/rule.Tests.ps1' "Import-Module (Join-Path `$PSScriptRoot 'lib/Rule.psm1')`n"
  Set-RepoFile 'tools/no-driver.Tests.ps1' "& (Join-Path `$PSScriptRoot 'dev.ps1') test`n"
  Set-RepoFile 'tools/my-dev.ps1' "& (Join-Path `$PSScriptRoot 'my-dev.ps1')`n"
  Set-RepoFile 'tools/README.md' "lib/Rule.psm1 is the rule`n"
  Set-RepoFile 'tools/raises/R1.json' "{}`n"
  Set-RepoFile 'tools/raise-check.ps1' "Get-ChildItem (Join-Path `$PSScriptRoot 'raises') -Filter *.json`n"
  Set-RepoFile 'domain/gfx/tests/water_reference.h' "#pragma once`n"
  Set-RepoFile 'domain/gfx/tests/water_helpers.h' "#include `"water_reference.h`"`n"
  Set-RepoFile 'systems/water/tests/water_tests.cpp' "#include <water_helpers.h>`n"
  & git -C $repo init -q 2>$null
  & git -C $repo add -A 2>$null

  $changed = @('content/flora/oak.flora.json', 'tools/gpu-lock.ps1', 'tests/support/tile_fixture.h',
               'domain/gfx/shaders/brdf.slang', 'cmake/EngineCloth.cmake', 'cmake/EngineGlobal.cmake',
               'tools/lib/Rule.psm1', 'domain/gfx/tests/water_reference.h', 'tools/raises/R1.json', 'tools/rule.Tests.ps1',
               'tools/remote-build.ps1', 'tools/lib/Ssh.psm1', 'tools/docs-check.sh')
  # From the repository's root, as `dev.ps1 test -Affected` runs it: where PowerShell expands a
  # native command's wildcards (Linux, macOS), the root's CMakeLists.txt is what `*CMakeLists.txt`
  # would turn into if the grep's pathspecs ever reached git through `& git` again.
  Push-Location -LiteralPath $repo
  try { $found = @(Get-AffectedMentions -Root $repo -Changed $changed) } finally { Pop-Location }
  function Has([string]$kind, [string]$target, [string]$file) { @($found | Where-Object { $_.kind -eq $kind -and $_.target -eq $target -and $_.file -eq $file }).Count -gt 0 }
  Test-That 'a scene that refers to a changed file by ../.. is found, and its directory with it' { Has 'refers' 'content/flora' 'content/test-scenes/forest/scene.json' }
  Test-That 'and the directories that refer to that one, but not a page that names it' {
    (Has 'refers' 'content/test-scenes' 'content/budgets/budgets.json') -and -not (Has 'refers' 'content/test-scenes' 'content/flora/README.md')
  }
  Test-That 'a test that names the scene''s directory reads it' { Has 'reads' 'content/test-scenes' 'systems/renderer/tests/scene_tests.cpp' }
  Test-That 'a comment that names a directory reads nothing' { -not (Has 'reads' 'content/flora' 'domain/gfx/src/comment.cpp') }
  Test-That 'a path built from "content" reads every directory, a log category called so does not' {
    (Has 'reads' 'content/*' 'domain/gfx/src/pieces.cpp') -and -not (Has 'reads' 'content/*' 'domain/gfx/src/log.cpp')
  }
  Test-That 'a test that runs a script from the tree reads that script, by its path (T313)' {
    (Has 'reads' 'tools/gpu-lock.ps1' 'foundation/io/tests/lock_tests.cpp') -and -not (Has 'reads' 'tools' 'foundation/io/tests/lock_tests.cpp')
  }
  Test-That 'a line that names tools/ alone reads any script, and a name that is no file reads a directory (T313)' {
    (Has 'reads' 'tools' 'systems/renderer/tests/pieces_tests.cpp') -and (Has 'reads' 'tools/list/' 'domain/gfx/src/rpc.cpp')
  }
  Test-That 'a support header is found through the support header that includes it' {
    (Has 'includes' 'tests/support/tile_fixture.h' 'tests/support/wrapper.h') -and (Has 'includes' 'tests/support/tile_fixture.h' 'systems/renderer/tests/tile_tests.cpp')
  }
  Test-That 'a shader is found through the shaders that include it, across directories' {
    (Has 'slang' 'domain/gfx/shaders/brdf.slang' 'domain/gfx/shaders/material.slang') -and (Has 'slang' 'domain/gfx/shaders/brdf.slang' 'systems/cloth/shaders/cloth.slang')
  }
  Test-That 'a helper of definitions is called from a module''s CMakeLists, and its include() is no call' {
    (Has 'cmake' 'cmake/EngineCloth.cmake' 'systems/cloth/CMakeLists.txt') -and -not (Has 'cmake' 'cmake/EngineCloth.cmake' 'CMakeLists.txt') -and
    -not (Has 'cmake' 'cmake/EngineCloth.cmake' '*')
  }
  Test-That 'a helper that sets a variable at its top is everything''s' { Has 'cmake' 'cmake/EngineGlobal.cmake' '*' }
  Test-That 'a module of tools/ is run by the scripts that import it and by those that run them' {
    (Has 'runs' 'tools/lib/Rule.psm1' 'tools/dev.ps1') -and (Has 'runs' 'tools/lib/Rule.psm1' 'tools/rule.Tests.ps1') -and
    (Has 'runs' 'tools/lib/Rule.psm1' 'tools/no-driver.Tests.ps1')
  }
  Test-That 'but not by a script whose name only ends with the same name, nor by a page' {
    -not (Has 'runs' 'tools/lib/Rule.psm1' 'tools/my-dev.ps1') -and -not (Has 'runs' 'tools/lib/Rule.psm1' 'tools/README.md')
  }
  Test-That 'a file of a directory under tools/ is run by the script that reads the directory' { Has 'runs' 'tools/raises/R1.json' 'tools/raise-check.ps1' }
  Test-That 'a test script that names another test script runs nothing, and a changed test script is run by nothing of tools/ (T313)' {
    -not (Has 'runs' 'tools/lib/Rule.psm1' 'tools/naming.Tests.ps1') -and @($found | Where-Object { $_.kind -eq 'runs' -and $_.target -eq 'tools/rule.Tests.ps1' }).Count -eq 0
  }
  function RunsOf([string]$target) { @($found | Where-Object { $_.kind -eq 'runs' -and $_.target -eq $target } | ForEach-Object { $_.file } | Sort-Object) }
  Test-That 'remote-build.ps1 is run by gate.ps1''s table, by the test that joins its path, and by gate.Tests.ps1 through gate.ps1 (T314)' {
    ((RunsOf 'tools/remote-build.ps1') -join ',') -eq 'tools/gate.ps1,tools/gate.Tests.ps1,tools/linux-build.Tests.ps1'
  }
  Test-That 'and not by the module whose comment names it, the script whose help does, nor what imports or runs those (T314)' {
    $none = @('tools/lib/Ssh.psm1', 'tools/test-costs.ps1', 'tools/test-costs.Tests.ps1', 'tools/dev.ps1', 'tools/no-driver.Tests.ps1', 'tools/slot.ps1', 'tools/slot.Tests.ps1')
    @(RunsOf 'tools/remote-build.ps1' | Where-Object { $_ -in $none }).Count -eq 0
  }
  Test-That 'a hub is followed from the scripts that run it: dev.ps1 from gate.ps1 and no-driver.Tests.ps1, not slot.ps1''s comment and message (T314)' {
    ((RunsOf 'tools/lib/Ssh.psm1') -join ',') -eq 'tools/dev.ps1,tools/gate.ps1,tools/gate.Tests.ps1,tools/no-driver.Tests.ps1'
  }
  Test-That 'a command line a container runs names its scripts (T314)' { ((RunsOf 'tools/docs-check.sh') -join ',') -eq 'tools/linux-build.ps1' }
  Test-That 'a test header is found through the test header that includes it, in another module''s tests' {
    (Has 'includes' 'domain/gfx/tests/water_reference.h' 'domain/gfx/tests/water_helpers.h') -and
    (Has 'includes' 'domain/gfx/tests/water_reference.h' 'systems/water/tests/water_tests.cpp')
  }
  & git -C $repo -c user.email=t@example.invalid -c user.name=t commit -q -m fixture 2>$null
  $rev = (& git -C $repo rev-parse HEAD).Trim()
  Set-RepoFile 'systems/renderer/tests/scene_tests.cpp' "int nothing;`n"
  $atRev = @(Get-AffectedMentions -Root $repo -Changed @('content/flora/oak.flora.json') -Rev $rev)
  Test-That 'with -Rev it reads the commit, not the working tree' {
    @($atRev | Where-Object { $_.kind -eq 'reads' -and $_.file -eq 'systems/renderer/tests/scene_tests.cpp' }).Count -eq 1
  }
}
finally {
  if (Test-Path -LiteralPath $repo) { Remove-Item -LiteralPath $repo -Recurse -Force -ErrorAction SilentlyContinue }
}

# The real edges T314 names, on the checkout this file is in (git grep, read-only, seconds): a
# change to tools/remote-build.ps1 selects the tests that run it — tools.linux_build (its test
# joins the script's path), tools.gate and tools.gate_scenarios (gate.Tests.ps1 runs gate.ps1,
# whose leg table names it) — so a rule grown too narrow fails here; and none that reach it only
# through a name in a comment or a message (tools.slot, tools.no_driver, tools.build_tree reach
# dev.ps1, which the rule before T314 met through remote-build's name in tools/lib/'s comments).
# The commands are the ones cmake/EngineTesting.cmake registers, written here because no build
# directory is read. Skipped, saying so, where the checkout is no git work tree (a container's
# copy of the source).
Write-Host 'the real tree (T314): what tools/remote-build.ps1 reaches'
$checkout = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$tracked = @(& git -C $checkout ls-files -- 'tools/remote-build.ps1' 'tools/gate.ps1' 2>$null)
if ($LASTEXITCODE -ne 0 -or $tracked.Count -ne 2) {
  Write-Host '  skipped: the checkout is not a git work tree that holds tools/remote-build.ps1 and tools/gate.ps1'
} else {
  $realRuns = @(Get-AffectedMentions -Root $checkout -Changed @('tools/remote-build.ps1') | Where-Object { $_.kind -eq 'runs' })
  $realMap = @{
    'tools.linux_build' = @('tools/linux-build.Tests.ps1'); 'tools.gate' = @('tools/gate.Tests.ps1')
    'tools.gate_scenarios' = @('tools/gate.Tests.ps1'); 'tools.slot' = @('tools/slot.Tests.ps1')
    'tools.no_driver' = @('tools/no-driver.Tests.ps1'); 'tools.build_tree' = @('tools/build-tree.Tests.ps1')
    'tools.lint' = @('tools/lint.Tests.ps1'); 'tools.structure_check' = @('tools/structure-check.Tests.ps1')
  }
  $r = Get-AffectedTests -Modules $edgeModules -Layers $layers -Changed @('tools/remote-build.ps1') -Mentions $realRuns -ToolTests $realMap
  $realFiles = @($realRuns | ForEach-Object { $_.file } | Sort-Object)
  Write-Host "       runs: $($realFiles -join ', ')"
  Test-That 'tools/remote-build.ps1 selects tools.linux_build, tools.gate and tools.gate_scenarios (T314)' {
    (Runs $r 'tools.linux_build') -and (Runs $r 'tools.gate') -and (Runs $r 'tools.gate_scenarios') -and $r.Modules.Count -eq 0
  }
  Test-That 'and not a test that reaches it through a comment, a help block or a message: no dev.ps1, no module of tools/lib/ (T314)' {
    -not (Runs $r 'tools.slot') -and -not (Runs $r 'tools.no_driver') -and -not (Runs $r 'tools.build_tree') -and -not (Runs $r 'tools.lint') -and
    -not (Runs $r 'tools.structure_check') -and -not ($realFiles -contains 'tools/dev.ps1') -and @($realFiles | Where-Object { $_ -like 'tools/lib/*' }).Count -eq 0
  }
}

Write-Host ''
if ($failures.Count -gt 0) {
  Write-Host "$($failures.Count) of $checks checks failed" -ForegroundColor Red
  exit 1
}
Write-Host "all $checks checks passed"
exit 0
