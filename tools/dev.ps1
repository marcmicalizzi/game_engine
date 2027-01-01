#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Single entry point for building, testing, and linting the engine.

.DESCRIPTION
  tools/dev.ps1 <command> [-Preset <name>] [-Filter <regex>] [-Case <name>] [-Affected [-Base <ref>]] [-Verbose]

  Commands:
    configure   Run CMake with the preset (default: msvc-debug on Windows, linux-clang-debug on Linux).
                On Windows, in an agent's worktree (under .claude\worktrees\) or the merge gate's
                (branch `gate`), with ccache 4.13 or later on PATH, every compile goes through
                ccache into one cache for the machine (<main checkout>_local\ccache, or
                $env:ENGINE_CCACHE_DIR), so an unchanged file another checkout compiled is a hit;
                debug information then goes in the object (/Z7), since ccache cannot cache /Zi.
                Off in the primary checkout unless ENGINE_CCACHE=1, because a cached object's
                debug information names the checkout that compiled it first; ENGINE_CCACHE=0 is
                off everywhere (tools/lib/CompilerCache.psm1, docs/ci/local-linux.md "The
                compiler cache"). A tree whose launcher no longer matches is configured again.
                The shaders have a cache of their own by the same rules (ENGINE_SHADER_CACHE=1
                or 0, the store <main checkout>_local\shader-cache or $env:ENGINE_SHADER_CACHE_DIR;
                docs/ci/what-to-run.md, "The shader cache"), on any system, ccache or none.
    build       Build the preset (configures first if needed: no CMakeCache.txt, or a build.ninja
                missing or holding no build statement, which it names and configures again, and
                refuses if the configure leaves it so; tools/lib/BuildTree.psm1, roadmap T320;
                `test` and `bench` build through it). -Affected builds only what
                `test -Affected` would run: the affected modules' libraries, tests and benches,
                the apps that link them, what their tests start (modules.json's
                test_reach.starts: a probe, an app, a game module), and every app when the
                tools' own tests run, since
                they start the apps (tools/lib/Affected.psm1, Get-AffectedTargets). A link that
                fails with LNK1236 or LNK1107 (a refused object or library) is repaired once: the
                files are moved to build/<preset>/lnk1236/, that target is rebuilt with
                CCACHE_RECACHE=1 at a lower parallel level, and the build runs again. What the
                kept files are goes in a line and in found.json beside them, and a second refusal of
                an object that has just linked elsewhere is linked once more alone before the build
                fails. One that fails with LNK1136 naming the image being linked has that image and
                its .ilk moved to build/<preset>/lnk1136/, and the build runs once more
                (docs/ci/local-linux.md, "A corrupt object at the link").
                A test source that does not compile because it started to read a path macro
                (ENGINE_SOURCE_DIR and its kin) since the last configure is configured for and
                built once more (docs/ci/test-paths.md, roadmap T395).
                Prints a time-stamped `edge: ` line when a configure, the build and a link repair
                end, and one `ccache: ` line of what the compiler cache answered in this build
                (docs/ci/run-records.md, roadmap T401).
    test       Run CTest for the preset. -Filter is a regex on test names. Tests take the
                machine-wide GPU lock themselves, per GPU device, so do not wrap this in
                tools/gpu-lock.ps1 run: that still works, and holds the GPU for the whole
                run again (docs/subsystems/gpu_lock.md). Exits 75 when a test gave up
                waiting for the lock and so did not run; 1 when one failed.
                -Affected runs the tests the change can reach and no others: the modules
                holding a file that differs from -Base (default main; committed, staged,
                unstaged and untracked all count), and the tests whose targets link or start
                one (modules.json's test edges, roadmap T31); a committed content directory,
                a support header, a tools script or a CMake helper reaches the modules whose
                files name it, include it or call it; what the rule cannot place (the build
                system's core, vendored code, the schema compiler) runs everything and says
                why (tools/lib/Affected.psm1). -AffectedRule modules is the older rule (the
                module graph, and everything above a changed capability's layer), -AffectedRule
                all selects everything; $env:ENGINE_AFFECTED_RULE says the same. It is what a
                change is tested with before it is handed over; the whole suites run at the merge.
                It builds what those tests need and nothing else, as `build -Affected` does.
                When engine-view's own cases (or what they read) changed, it names the run they
                are owed in msvc-minimal, before and after a green run (roadmap T238).
                -Jobs <n> runs <n> tests at once (`ctest -j`); without it a Windows preset runs
                one at a time, as it always has, and a Linux preset as its test preset says.
                The tests that can open a GPU device run as two chains (the resource locks
                `gpu_device.1` and `.2`, dealt by cost over the tests labelled `gpu`; one chain
                where the machine-wide GPU lock is not in use or a test's work allowance does not
                fit twice in its lock wait, as on the linux-server presets; ENGINE_TEST_GPU_CHAINS), so two of
                them run at once and the machine-wide lock orders their devices; the tests that
                can open a window run one at a time (`e2e_apps`); the wall-clock tests run alone
                (cmake/EngineTesting.cmake, docs/ci/what-to-run.md "Jobs", "Two GPU chains").
                -SkipInvariantGpu, in an off-configuration (modules.json says minimal or names a
                disabled capability), runs the tests labelled `config_invariant` (renderer, gfx:
                libraries that are the same code in every configuration) with the Vulkan
                drivers hidden, so their CPU cases run and their GPU cases skip as on a machine
                with no GPU, and then everything else as usual. In an all-on configuration it
                changes nothing. It is the merge gate's (docs/ci/what-to-run.md, "The
                off-configurations' GPU cases").
                -NoDriver runs the whole test run, in any configuration, with no Vulkan driver to
                find and the GPU lock's switch at 0 (tools/lib/NoDriver.psm1: five variables,
                put back when the run ends), so every GPU case skips, nothing asks for the
                machine-wide lock, and the two chains above are not held: with -Jobs the tests
                labelled `gpu` run beside each other. It is the no-driver form of a change that
                needs no GPU (docs/ci/what-to-run.md, "The no-driver form").
                Every ctest pass's LastTest.log is also kept beside it as
                LastTest-<yyyyMMdd-HHmmss>-<pass>.log (all, affected or filter, with -case behind
                it under -Case, and with -SkipInvariantGpu's two passes -invariant-no-driver and
                -rest), the newest 16,
                so a later pass or a rerun does not overwrite the seconds tools/test-costs.ps1
                reads (tools/lib/CTestLogs.psm1).
                When it ends, however it ends, it adds one line of JSON to
                build/<preset>/test-ledger.jsonl: the commit, the selection, the counts, the
                seconds and the failed tests (docs/ci/run-records.md, roadmap T401).
                -Case '<name>' runs one doctest case of the selected tests' executables, still
                through CTest: a case behind a sanitizer's first report, or the one case a mend
                taken out should fail (docs/ci/one-case.md, roadmap T524). The name is the whole
                name, in any case of letters, with * for any text and ? for any one character;
                a comma in it is handed on as ?, since doctest splits a filter at commas, and a
                character outside ASCII as *. Give -Filter with it: without one every test
                executable is started to look for the case. Only the tests that run doctest cases
                are started (no bench smoke run, lint, docs, structure or tool test). It prints
                how many cases ran and in which tests, and exits 1 when none did. Not with
                -SkipInvariantGpu; a case marked skip() is not run.
                In an elevated Windows shell both forms with no driver (-NoDriver, and
                -SkipInvariantGpu in an off-configuration) are refused before the build, with one
                line and exit 2: use an ordinary shell (roadmap T402).
    affected   Print what `test -Affected` would run, without building or running it.
    bench       Build, then run every engine_*_bench executable. -Filter is a glob on
                benchmark names; JSON lines land in build/<preset>/bench/<module>.jsonl.
                -GpuLock passes --gpu-lock to each: every executable waits for the
                machine-wide GPU lock, holds it while it measures, and releases it
                (docs/subsystems/bench.md, "The GPU lock").
    lint        Run the banned-pattern lint over the tree, and the licence check
                (tools/license-check.ps1: third_party/LICENSES.md against ADR-0014's list,
                every FetchContent declaration, and the preset's fetched licence files).
    docs        Check that the documentation moved with the code (tools/docs-check.ps1).
    format      Run clang-format in place over engine sources.
    modules     Print build/<preset>/modules.json.
    clean       Remove build/<preset>.

  On Windows the script locates Visual Studio through vswhere, imports the x64
  developer environment, and prefers the CMake and Ninja bundled with it, so
  nothing beyond Visual Studio and PowerShell 7 needs to be on PATH.
#>
[CmdletBinding()]
param(
  [Parameter(Position = 0)]
  [ValidateSet('configure', 'build', 'test', 'affected', 'bench', 'lint', 'docs', 'format', 'modules', 'clean')]
  [string]$Command = 'build',
  [string]$Preset,
  [string]$Filter,
  [string]$Case,
  [switch]$Affected,
  [string]$Base = 'main',
  [switch]$Fresh,
  [switch]$GpuLock,
  [ValidateRange(0, 64)][int]$Jobs = 0,
  [switch]$SkipInvariantGpu,
  [switch]$NoDriver,
  [ValidateSet('', 'edges', 'modules', 'all')][string]$AffectedRule = ''
)

$ErrorActionPreference = 'Stop'
# Only a test run has GPU cases to skip; a bench's GPU work is what -GpuLock is for.
if ($NoDriver -and $Command -ne 'test') { throw "-NoDriver is a test run's switch (tools/dev.ps1 test -NoDriver), not $Command's." }
# One doctest case (tools/lib/TestCase.psm1, roadmap T524). Asked for by the parameter being given and
# not by its value, so that -Case '' is refused and never a run of everything.
Import-Module (Join-Path $PSScriptRoot 'lib/TestCase.psm1') -Force
$CaseGiven = $PSBoundParameters.ContainsKey('Case')
$CasePattern = ''
if ($CaseGiven) {
  if ($Command -ne 'test') { throw "-Case is a test run's (tools/dev.ps1 test -Filter <regex> -Case '<name>'), not $Command's." }
  if ($SkipInvariantGpu) { throw '-Case runs one case, and -SkipInvariantGpu is the merge gate''s two passes over a suite; give one of them.' }
  $refusal = Get-TestCaseRefusal $Case
  if ($refusal) { throw "$refusal." }
  $CasePattern = ConvertTo-TestCasePattern $Case
}
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$IsWin = $IsWindows -or ($env:OS -eq 'Windows_NT')

if (-not $Preset) { $Preset = if ($IsWin) { 'msvc-debug' } else { 'linux-clang-debug' } }
$BuildDir = Join-Path $Root "build/$Preset"

function Import-VsDevEnvironment {
  if ($env:VSCMD_VER) { return }   # already inside a developer prompt
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found; install Visual Studio with the C++ workload.' }
  $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vsPath) { throw 'No Visual Studio installation with the C++ toolset was found.' }
  $devCmd = Join-Path $vsPath 'Common7\Tools\VsDevCmd.bat'
  Write-Verbose "Importing developer environment from $devCmd"
  # VsDevCmd.bat expects vswhere.exe on PATH for some of its probes.
  $env:PATH = "$(Split-Path $vswhere);$env:PATH"
  $envDump = & cmd.exe /d /c "`"$devCmd`" -arch=x64 -host_arch=x64 -no_logo && set"
  foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') { Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] }
  }
  # Prefer the bundled CMake and Ninja.
  $cmakeDir = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
  $ninjaDir = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
  $llvmDir  = Join-Path $vsPath 'VC\Tools\Llvm\x64\bin'
  foreach ($d in @($cmakeDir, $ninjaDir, $llvmDir)) { if (Test-Path $d) { $env:PATH = "$d;$env:PATH" } }
}

function Ensure-Tool([string]$name) {
  if (-not (Get-Command $name -ErrorAction SilentlyContinue)) { throw "$name not found on PATH." }
}

# Whether this checkout compiles through the machine's compiler cache (tools/lib/CompilerCache.psm1),
# decided once per invocation from the checkout's kind, ENGINE_CCACHE and the ccache on PATH.
function Get-CcacheSetup {
  if ($script:CcachePlan) { return $script:CcachePlan }
  Import-Module (Join-Path $PSScriptRoot 'lib/CompilerCache.psm1') -Force
  $gitDir = & git -C $Root rev-parse --path-format=absolute --git-dir 2>$null
  $commonDir = & git -C $Root rev-parse --path-format=absolute --git-common-dir 2>$null
  if (-not $gitDir -or -not $commonDir) {
    # Not a git checkout (an exported SDK, say): nothing to share a cache with, and nothing to decide by.
    $script:CcachePlan = [pscustomobject]@{ Enabled = $false; Reason = 'not a git checkout' }
    return $script:CcachePlan
  }
  $branch = & git -C $Root rev-parse --abbrev-ref HEAD 2>$null
  $kind = Get-CheckoutKind -Root $Root -GitDir $gitDir -CommonDir $commonDir -Branch "$branch"
  $mainRoot = [System.IO.Path]::GetFullPath((Split-Path -Parent $commonDir))
  # The shader compile cache decides by the same facts (Get-ShaderCacheSetup).
  $script:CheckoutKind = $kind
  $script:MainRoot = $mainRoot
  $exe = ''
  $version = $null
  $cmd = Get-Command ccache -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  # On PATH, or where winget put it for a shell started before the install (Find-Ccache).
  $found = Find-Ccache -OnPath "$(if ($cmd) { $cmd.Source })" -LocalAppData "$env:LOCALAPPDATA"
  # Asked only where the answer matters, so a primary checkout without ENGINE_CCACHE=1 never runs it.
  if ($found -and $env:ENGINE_CCACHE -ne '0' -and ($kind -in @('agent', 'gate') -or $env:ENGINE_CCACHE -eq '1')) {
    $exe = $found.Path
    $script:CcacheWhere = $found.Where
    $version = ConvertFrom-CcacheVersion "$(& $exe --version 2>$null | Select-Object -First 1)"
  }
  $script:CcachePlan = Get-CcachePlan -Kind $kind -Setting "$env:ENGINE_CCACHE" -Exe $exe -Version $version `
                                      -MainRoot $mainRoot -CacheDir "$env:ENGINE_CCACHE_DIR" -IsWindows $IsWin
  return $script:CcachePlan
}

# Whether this checkout's shaders compile through the machine's shader compile cache
# (tools/lib/CompilerCache.psm1, Get-ShaderCachePlan): the same kinds of checkout as ccache, decided by
# ENGINE_SHADER_CACHE, on every system, with or without a ccache.
function Get-ShaderCacheSetup {
  if ($script:ShaderCachePlan) { return $script:ShaderCachePlan }
  $null = Get-CcacheSetup   # imports the module and finds the checkout's kind
  if (-not $script:CheckoutKind) {
    $script:ShaderCachePlan = [pscustomobject]@{ Enabled = $false; Reason = 'not a git checkout' }
    return $script:ShaderCachePlan
  }
  $script:ShaderCachePlan = Get-ShaderCachePlan -Kind $script:CheckoutKind -Setting "$env:ENGINE_SHADER_CACHE" `
                                                -MainRoot $script:MainRoot -CacheDir "$env:ENGINE_SHADER_CACHE_DIR"
  return $script:ShaderCachePlan
}

function Invoke-Configure {
  Ensure-Tool cmake
  $args = @('--preset', $Preset)
  if ($Fresh) { $args += '--fresh' }
  $plan = Get-CcacheSetup
  $cacheArgs = @(Get-CcacheConfigureArgs -Plan $plan -CachedLauncher (Read-CachedLauncher $BuildDir))
  $args += $cacheArgs
  $shaderPlan = Get-ShaderCacheSetup
  $args += @(Get-ShaderCacheConfigureArgs -Plan $shaderPlan -CachedDir (Read-CachedShaderCacheDir $BuildDir))
  if ($shaderPlan.Enabled) {
    Write-Host "shader cache: on ($($shaderPlan.Reason)); store $($shaderPlan.Dir)" -ForegroundColor Cyan
  } else {
    Write-Verbose "shader cache: off ($($shaderPlan.Reason))"
  }
  if ($plan.Enabled) {
    Write-Host "ccache: on ($($plan.Reason)); cache $($plan.CacheDir), base_dir $($plan.BaseDir), ccache $($plan.Version) at $($plan.Exe) (from $script:CcacheWhere)" -ForegroundColor Cyan
  } elseif ($cacheArgs.Count -gt 0 -or $env:ENGINE_CCACHE) {
    Write-Host "ccache: off ($($plan.Reason))" -ForegroundColor Cyan
  } else {
    Write-Verbose "ccache: off ($($plan.Reason))"
  }
  $started = Get-Date
  Push-Location $Root
  try { & cmake @args; $code = $LASTEXITCODE }
  finally { Pop-Location }
  Write-RunEdge $(if ($code -eq 0) { 'configure done' } else { 'configure failed' }) $started
  if ($code -ne 0) { throw "cmake configure failed ($code)" }
}

function Invoke-Build {
  # A configured tree is a CMakeCache.txt beside a build.ninja that holds a build statement
  # (tools/lib/BuildTree.psm1, roadmap T320): a failed configure can leave the cache without the
  # file, and a tree has been found with the file at 2 bytes, which ninja builds as "no work to do"
  # and exits 0. Either is configured again, saying so, and refused if the configure does not mend
  # it: a green that built nothing is not a green. A tree whose compiler launcher is not the one
  # this checkout now wants (ccache installed since, ENGINE_CCACHE changed) is configured again;
  # that changes every compile command, so its next build is whole.
  $tree = Get-BuildTreeState -BuildDir $BuildDir
  $configured = $tree.Configured
  if ($tree.State -in @('ninja-missing', 'ninja-empty')) {
    Write-Host "build/${Preset}: $($tree.Reason); configuring again" -ForegroundColor Yellow
  }
  $plan = Get-CcacheSetup   # first: it imports the module the next line calls
  $relaunch = $configured -and (Test-CcacheReconfigure -Plan $plan -CachedLauncher (Read-CachedLauncher $BuildDir))
  $relaunch = $relaunch -or ($configured -and (Test-ShaderCacheReconfigure -Plan (Get-ShaderCacheSetup) -CachedDir (Read-CachedShaderCacheDir $BuildDir)))
  $configuredNow = $Fresh -or -not $configured -or $relaunch
  if ($configuredNow) {
    Invoke-Configure
    $tree = Get-BuildTreeState -BuildDir $BuildDir
    if (-not $tree.Configured) {
      throw "build/${Preset} is not configured after a configure: $($tree.Reason). Nothing was built; run: tools/dev.ps1 configure -Preset $Preset -Fresh"
    }
  }
  Ensure-Tool cmake
  $buildArgs = @('--build', '--preset', $Preset)
  if ($Affected) {
    $result = Get-Affected
    if (-not $result.All) {
      $targets = @(Get-AffectedBuildTargets $result)
      if ($targets.Count -eq 0) {
        Write-Host '  build: nothing; no affected module has a target in this preset' -ForegroundColor Cyan
        return
      }
      Write-Host ("  build: {0} target(s): {1}" -f $targets.Count, ($targets -join ' ')) -ForegroundColor Cyan
      $buildArgs += @('--target') + $targets
    }
  }
  Invoke-RecordedBuild $buildArgs
}

# The build itself, with the one repair of a corrupt object. Invoke-RecordedBuild calls it, between
# its two readings of the compiler cache.
function Invoke-BuildWithRepair([string[]]$buildArgs) {
  $started = [DateTime]::UtcNow
  $built = Invoke-CMakeBuild $buildArgs
  if ($built.Code -eq 0) { return }
  # A path macro is given to the sources that read it, found at configure (cmake/EngineTestPaths.cmake,
  # T395): an error that names one may be a source that reads it since. Configured and built once more,
  # unless this build has just configured: its list of readers is then as new as the sources.
  $unread = @(Find-MissingTestPath -Lines $built.Lines -BuildDir $BuildDir)
  if ($unread.Count -gt 0 -and -not $configuredNow) {
    Write-Host "build: an error names $($unread -join ', '), which a source is given at configure; configuring again and building once more" -ForegroundColor Yellow
    Invoke-Configure
    $started = [DateTime]::UtcNow
    $built = Invoke-CMakeBuild $buildArgs
    if ($built.Code -eq 0) { return }
  }
  # The image being linked refused as the linker's own earlier output (LNK1136, T473): it is moved
  # aside with its .ilk and the build runs once more. Refused again, the build fails; a refused object
  # in that second build is a first one, for the repair below.
  if (@(Find-CorruptImage $built.Lines).Count -gt 0) {
    $kept = Join-Path $BuildDir ("lnk1136/{0:yyyyMMdd-HHmmss}" -f (Get-Date))
    $started = [DateTime]::UtcNow
    $built = Repair-CorruptImage -Built $built -BuildDir $BuildDir -KeptDir $kept -Build { Invoke-CMakeBuild $buildArgs }
    if ($built.Code -eq 0) { return }
    if ($built.Again.Count -gt 0) { throw "build failed ($($built.Code)): LNK1136 again, in $($built.Again -join ', ')" }
  }
  # An object refused at the link (LNK1236; docs/ci/local-linux.md, "A corrupt object at the link"):
  # the object and its library are removed, that target is rebuilt once with the cache told to
  # compile and store again, and the build runs once more. The object is likely not at fault, and
  # compiling it again not what lets the next link pass. Anything else fails as it always did.
  $ninja = Get-NinjaProgram
  $query = { param($target) & $ninja -C $BuildDir -t query $target 2>$null }
  $repairs = @(Get-CorruptObjectRepair -Lines $built.Lines -Query $query)
  if ($repairs.Count -eq 0) { throw "build failed ($($built.Code))" }
  foreach ($r in $repairs) {
    if ($r.Remove.Count -eq 0) {
      Write-Host "build: $($r.Code) in $($r.Named), which the build graph does not show; not retried" -ForegroundColor Yellow
      throw "build failed ($($built.Code))"
    }
  }
  $repairStarted = Get-Date
  Write-RunEdge 'link repair begun'
  # Read before anything is built again: the next link writes these images and their .ilk anew. It is
  # a report, so a fault in it is said and the repair goes on.
  $links = $null
  $images = @()
  $linkCommand = { param($target) & $ninja -C $BuildDir -t commands -s $target 2>$null }
  try {
    $links = Get-LinkResult $built.Lines
    $images = @(Get-RefusedImage $links $linkCommand $started)
  }
  catch { Write-Host "build: the refused links were not read: $($_.Exception.Message)" -ForegroundColor Yellow }
  # The refused files are moved aside, not deleted: they are the evidence (T377). Every LNK1236
  # object read so far was well formed; a library was refused twice with LNK1107 (cannot read at ...)
  # while free commit fell from 53 to 29 GB (2026-11-14) and linked at parallel level 4 with 38 GB
  # free, so the line says the free commit and the rebuild runs at a quarter of the cores, at most 4.
  $kept = Join-Path $BuildDir ("lnk1236/{0:yyyyMMdd-HHmmss}" -f (Get-Date))
  $free = ''
  if ($IsWin) {
    try { $free = ", {0:N1} GB of commit free" -f ((Get-CimInstance Win32_OperatingSystem).FreeVirtualMemory / 1MB) } catch { }
  }
  $jobs = [Math]::Max(1, [Math]::Min(4, [int][Math]::Floor([Environment]::ProcessorCount / 4)))
  foreach ($r in $repairs) {
    foreach ($f in $r.Remove) {
      $from = Join-Path $BuildDir $f
      if (-not (Test-Path -LiteralPath $from)) { continue }
      $to = Join-Path $kept $f
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
      Move-Item -LiteralPath $from -Destination $to -Force
    }
    $sizes = ($r.Remove | ForEach-Object { $i = Get-Item -LiteralPath (Join-Path $kept $_) -ErrorAction Ignore; if ($i) { "$($i.Length) B" } }) -join ', '
    Write-Host ("build: {0} (a refused object or library) in {1}: moved {2} ({3}) to {4}, rebuilding {5} once with CCACHE_RECACHE=1 at -j {6}{7}" -f
                $r.Code, $r.Named, ($r.Remove -join ', '), $sizes, $kept, $r.Target, $jobs, $free) -ForegroundColor Yellow
  }
  $recache = $env:CCACHE_RECACHE
  $env:CCACHE_RECACHE = '1'
  try { $rebuilt = Invoke-CMakeBuild (@('--build', '--preset', $Preset, '--parallel', "$jobs", '--target') + @($repairs | ForEach-Object { $_.Target })) }
  finally { $env:CCACHE_RECACHE = $recache }
  Write-RunEdge $(if ($rebuilt.Code -eq 0) { 'link repair done' } else { 'link repair failed' }) $repairStarted
  $found = Write-RepairFinding -Repairs $repairs -KeptDir $kept -Links $links -Images $images -Query $query -FreeCommit $free
  if ($rebuilt.Code -ne 0) { throw "build failed ($($rebuilt.Code))" }
  $started = [DateTime]::UtcNow
  $again = Invoke-CMakeBuild $buildArgs
  if ($again.Code -eq 0) { return }
  # Refused again (T377). An object another link has just taken is not bad bytes, so the refused
  # links run once more, alone and one at a time, and then the build. Anything else fails here, a
  # fault in the decision too; a fault in the report about it costs the report alone.
  try {
    $lone = Get-LoneLinkRetry -Lines $again.Lines -Earlier $built.Lines -Rebuilt @($repairs | ForEach-Object { $_.Target }) -Query $query
  }
  catch {
    Write-Host "build: the second refusal was not read: $($_.Exception.Message)" -ForegroundColor Yellow
    throw "build failed ($($again.Code))"
  }
  $second = [ordered]@{ refused = @(); running = @(); elsewhere = @($lone.Elsewhere); decision = $lone.Reason; linked_alone = $null }
  try {
    $secondLinks = Get-LinkResult $again.Lines
    $second.running = @($secondLinks.Beside)
    $second.refused = @(Get-RefusedImage $secondLinks $linkCommand $started)
  }
  catch { Write-Host "build: the links refused again were not read: $($_.Exception.Message)" -ForegroundColor Yellow }
  if ($lone.Targets.Count -eq 0) {
    Save-RepairFinding $kept $found $second
    if ($second.refused.Count -gt 0) { Write-Host "build: a second refusal is not tried again: $($lone.Reason)" -ForegroundColor Yellow }
    throw "build failed ($($again.Code))"
  }
  Write-Host ("build: {0} refused again, though {1} took the same object: linking once more alone (--parallel 1)" -f
              ($lone.Targets -join ', '), ($lone.Elsewhere -join ', ')) -ForegroundColor Yellow
  $alone = Invoke-CMakeBuild (@('--build', '--preset', $Preset, '--parallel', '1', '--target') + $lone.Targets)
  $second.linked_alone = $alone.Code -eq 0
  Save-RepairFinding $kept $found $second
  if ($alone.Code -ne 0) { throw "build failed ($($alone.Code))" }
  $last = Invoke-CMakeBuild $buildArgs
  if ($last.Code -ne 0) { throw "build failed ($($last.Code))" }
}

# The outputs whose links were refused, and for each whether its image and its .ilk are still there (a
# link that finds either gone is a full one, whatever the object holds), whether its command asks for
# a whole link, and whether it had linked in this tree before the build that began at -Since
# (Test-LinkedBefore; $null when its files cannot say): a refused whole link or first link is not the
# incremental state's doing (T377; docs/ci/local-linux.md, "A corrupt object at the link").
function Get-RefusedImage($result, [scriptblock]$CommandOf, [DateTime]$Since) {
  foreach ($refusal in $result.Refused) {
    $image = Join-Path $BuildDir $refusal.Output
    $symbols = [System.IO.FileInfo]::new([System.IO.Path]::ChangeExtension($image, '.pdb'))
    $state = [System.IO.FileInfo]::new([System.IO.Path]::ChangeExtension($image, '.ilk'))
    $symbolsMade = if ($symbols.Exists) { $symbols.CreationTimeUtc } else { $null }
    $stateMade = if ($state.Exists) { $state.CreationTimeUtc } else { $null }
    [ordered]@{
      output = $refusal.Output; named = $refusal.Named
      image_left = Test-Path -LiteralPath $image
      ilk_left = $state.Exists
      whole_link = Test-WholeLink @(& $CommandOf $refusal.Output)
      linked_before = Test-LinkedBefore -Symbols $symbolsMade -State $stateMade -Since $Since
    }
  }
}

# What a repair found: a line for each kept object, one for the links, and found.json beside the
# kept files (docs/ci/local-linux.md, "A corrupt object at the link"). Returns what it wrote, or
# $null; it never fails a build. -Links is $null when the build's output could not be read.
function Write-RepairFinding([object[]]$Repairs, [string]$KeptDir, $Links, [object[]]$Images, [scriptblock]$Query, [string]$FreeCommit) {
  try {
    $objects = foreach ($repair in $Repairs) {
      foreach ($path in $repair.Objects) {
        $streams = New-Object System.Collections.Generic.List[System.IO.Stream]
        # The kept object, its kept library and the object compiled again: each opened if it is there,
        # and shared whole, so that reading one keeps no compiler, archiver or linker from it.
        $open = {
          param($file)
          if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return $null }
          $stream = [System.IO.FileStream]::new($file, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]'ReadWrite, Delete')
          $streams.Add($stream)
          return $stream
        }
        try {
          $object = & $open (Join-Path $KeptDir $path)
          if ($null -eq $object) { continue }
          $archive = if ($repair.Library) { & $open (Join-Path $KeptDir $repair.Library) } else { $null }
          $finding = Compare-KeptObject $object $archive (Split-Path -Leaf $path) (& $open (Join-Path $BuildDir $path))
          Write-Host (Format-KeptObject $path $finding) -ForegroundColor Yellow
          $finding.Insert(0, 'path', $path)
          $finding
        }
        finally { foreach ($opened in $streams) { $opened.Dispose() } }
      }
    }
    $running = foreach ($repair in $(if ($null -ne $Links) { $Repairs })) {
      $users = @(ConvertFrom-NinjaQueryOutput @(& $Query $repair.Target) | ForEach-Object { ConvertTo-NinjaPath $_ })
      [ordered]@{ file = $repair.Target; links = @($Links.Beside | Where-Object { $_ -in $users }) }
    }
    foreach ($image in $Images) {
      Write-Host ("build: refused in {0}: its image was {1} and its .ilk {2}{3}{4}" -f $image.output,
                  $(if ($image.image_left) { 'left' } else { 'gone' }), $(if ($image.ilk_left) { 'left' } else { 'gone' }),
                  $(if ($image.whole_link) { '; a whole link' }), $(if ($null -ne $image.linked_before -and -not $image.linked_before) { '; its first link in this tree' })) -ForegroundColor Yellow
    }
    foreach ($entry in $running) {
      Write-Host "build: links of $($entry.file) running when the first was refused: $(if ($entry.links.Count) { $entry.links -join ', ' } else { 'none' })" -ForegroundColor Yellow
    }
    $found = [ordered]@{
      preset = $Preset; free_commit = $FreeCommit.TrimStart(',', ' '); refused = @($Images); running = @($running)
      objects = @($objects); second = $null
    }
    Save-RepairFinding $KeptDir $found $null
    return $found
  }
  catch {
    Write-Host "build: what the repair found was not written: $($_.Exception.Message)" -ForegroundColor Yellow
    return $null
  }
}

function Save-RepairFinding([string]$KeptDir, $Found, $Second) {
  if ($null -eq $Found) { return }
  try {
    $Found.second = $Second
    New-Item -ItemType Directory -Force -Path $KeptDir | Out-Null
    ConvertTo-Json $Found -Depth 8 | Set-Content -LiteralPath (Join-Path $KeptDir 'found.json')
  }
  catch { Write-Host "build: found.json was not written: $($_.Exception.Message)" -ForegroundColor Yellow }
}

# One `cmake --build`, its output shown as it comes and kept for the LNK1236 check above.
function Invoke-CMakeBuild([string[]]$arguments) {
  $lines = @()
  Push-Location $Root
  try {
    & cmake @arguments | Tee-Object -Variable lines | Out-Host
    $code = $LASTEXITCODE
  }
  finally { Pop-Location }
  return [pscustomobject]@{ Code = $code; Lines = @($lines) }
}

function Get-NinjaProgram {
  $ninja = Select-String -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt') -Pattern '^CMAKE_MAKE_PROGRAM(:[A-Z]+)?=(.*)$' |
    Select-Object -First 1 | ForEach-Object { $_.Matches[0].Groups[2].Value }
  if (-not $ninja) { $ninja = 'ninja' }
  return $ninja
}

# The targets of an affected set that this build tree has (tools/lib/Affected.psm1). The tree's own
# ninja lists them: CMake writes a phony alias for every target.
function Get-AffectedBuildTargets($result) {
  $ninja = Select-String -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt') -Pattern '^CMAKE_MAKE_PROGRAM(:[A-Z]+)?=(.*)$' |
    Select-Object -First 1 | ForEach-Object { $_.Matches[0].Groups[2].Value }
  if (-not $ninja) { $ninja = 'ninja' }
  $lines = & $ninja -C $BuildDir -t targets all 2>$null
  if ($LASTEXITCODE -ne 0) { throw "ninja -t targets failed in $BuildDir ($LASTEXITCODE)" }
  $available = @(ConvertFrom-NinjaTargets -Lines @($lines))
  # What the selected modules' tests start, declared where each start is (roadmap T264:
  # modules.json's `test_reach.starts`; `platform.error_mode`'s probe is one).
  $tree = Get-Content -LiteralPath (Join-Path $BuildDir 'modules.json') -Raw | ConvertFrom-Json
  $graph = $tree.modules
  # And what a selected test that is no module's starts (roadmap T279: modules.json's `tests`,
  # declared where the test is registered); a tree configured before it has none.
  $declared = if ($tree.PSObject.Properties['tests']) { @($tree.tests) } else { @() }
  # And, behind it, a selected test's own executables that no start declares (roadmap T225), read
  # from the CTest files the configure wrote: CTest's own listing leaves out the command of a test
  # whose executable is not built yet, which is every helper this build has still to make (T264).
  $buildRoot = (Resolve-Path -LiteralPath $BuildDir).Path
  $helpers = @(Get-TestHelperTargets -Json (Get-CTestCommands -BuildDir $buildRoot) -Filter $result.Filter -Available $available -BuildDir $buildRoot)
  return Get-AffectedTargets -Modules $result.Modules -Apps $result.Apps -Helpers $helpers -Graph @($graph) -Available $available -Tests $declared -Filter $result.Filter
}

# `ctest --show-only=json-v1` over the preset's tree, once per invocation; empty without a CTest file.
function Get-CTestListing {
  if ($null -ne $script:CTestListing) { return $script:CTestListing }
  $script:CTestListing = ''
  if ((Get-Command ctest -ErrorAction SilentlyContinue) -and (Test-Path -LiteralPath (Join-Path $BuildDir 'CTestTestfile.cmake'))) {
    $text = (& ctest --test-dir $BuildDir --show-only=json-v1 2>$null) -join "`n"
    if ($LASTEXITCODE -eq 0) { $script:CTestListing = $text }
  }
  return $script:CTestListing
}

# What the change against -Base can reach, from the preset's module graph (tools/lib/Affected.psm1).
# Once per invocation: `test -Affected` asks before its build and again for its tests.
function Get-Affected {
  if ($script:AffectedResult) { return $script:AffectedResult }
  $script:AffectedResult = Get-AffectedOnce
  return $script:AffectedResult
}

function Get-AffectedOnce {
  $graph = Join-Path $BuildDir 'modules.json'
  if (-not (Test-Path -LiteralPath $graph)) { throw "no $graph; run: tools/dev.ps1 configure -Preset $Preset" }
  Import-Module (Join-Path $PSScriptRoot 'lib/Affected.psm1') -Force
  $json = Get-Content -LiteralPath $graph -Raw | ConvertFrom-Json
  $changed = @(Get-ChangedPaths -Root $Root -Base $Base)
  # The rule (roadmap T31): the test edges by default; `modules` the older module-graph rule,
  # `all` everything. -AffectedRule wins over $env:ENGINE_AFFECTED_RULE.
  $rule = if ($AffectedRule) { $AffectedRule } elseif ($env:ENGINE_AFFECTED_RULE) { $env:ENGINE_AFFECTED_RULE } else { 'edges' }
  if ($rule -notin @('edges', 'modules', 'all')) { throw "ENGINE_AFFECTED_RULE '$rule' is none of edges, modules, all" }
  $mentions = if ($rule -eq 'edges') { @(Get-AffectedMentions -Root $Root -Changed $changed) } else { @() }
  # Which tests run which script under tools/, from the commands CTest holds (roadmap T183): a
  # changed script selects those tests and not every tools.* test. No CTest file, no map, and the
  # rule runs every tools test for a change there, as before.
  $toolTests = $null
  if ($rule -eq 'edges') {
    $listing = Get-CTestListing
    if ($listing) { $toolTests = Get-ToolTests -Json $listing -Root $Root }
  }
  $result = Get-AffectedTests -Modules $json.modules -Layers $json.layers -Changed $changed -Mentions $mentions -Rule $rule -Disabled @($json.disabled_capabilities) -ToolTests $toolTests
  Write-Host ("affected: {0} path(s) differ from {1} (rule: {2})" -f $changed.Count, $Base, $rule) -ForegroundColor Cyan
  if ($result.All) {
    Write-Host "  everything: $($result.Reason)" -ForegroundColor Cyan
  } else {
    $touched = if ($result.Changed.Count -gt 0) { $result.Changed -join ', ' } else { 'no module' }
    Write-Host ("  changed: {0}" -f $touched) -ForegroundColor Cyan
    Write-Host ("  tests of {0} of {1} modules{2}: {3}" -f $result.Modules.Count, $json.modules.Count,
                $(if ($result.Filter -match '\^tools\\\.') { ", and the tools' own" } elseif (@($result.ToolTests).Count -gt 0) { ", and $(@($result.ToolTests) -join ' ')" } else { '' }),
                $(if ($result.Modules.Count -gt 0) { $result.Modules -join ' ' } else { 'only the lint and the documentation check' })) -ForegroundColor Cyan
  }
  foreach ($note in $result.Notes) { Write-Host "  $note" -ForegroundColor Cyan }
  $script:MinimalOwed = if (-not [bool]$json.minimal) { @($result.OffCases | Where-Object { $_ }) } else { @() }
  Show-MinimalOwed
  return $result
}

# T238: a change to engine-view's cases (or what they read) is owed the same cases in the minimal
# preset, which refuses a scene with a capability's block; said before the run and again after a
# green one, since the merge is otherwise the first minimal build to meet it (docs/ci/what-to-run.md,
# "What affected means").
function Show-MinimalOwed {
  if (@($script:MinimalOwed).Count -eq 0) { return }
  Write-Host ("  owed in msvc-minimal too (T238): {0}'s cases changed, and a build without a capability refuses a scene with its block; run: tools/dev.ps1 test -Preset msvc-minimal -Affected -Base {1}" -f
              ($script:MinimalOwed -join ', '), $Base) -ForegroundColor Yellow
}

function Show-Affected {
  $result = Get-Affected
  if (-not $result.All) {
    Write-Host "  ctest -R '$($result.Filter)'"
    if ((Get-BuildTreeState -BuildDir $BuildDir).Configured) {
      $targets = @(Get-AffectedBuildTargets $result)
      Write-Host ("  build -Affected: {0} target(s){1}" -f $targets.Count, $(if ($targets.Count) { ": $($targets -join ' ')" } else { '' }))
    }
  }
}

# Whether this preset's tree leaves a capability out (modules.json: `minimal`, or a disabled
# capability), which is when -SkipInvariantGpu has anything to skip.
function Test-OffConfiguration {
  $graph = Join-Path $BuildDir 'modules.json'
  if (-not (Test-Path -LiteralPath $graph)) { return $false }
  $json = Get-Content -LiteralPath $graph -Raw | ConvertFrom-Json
  return [bool]$json.minimal -or @($json.disabled_capabilities).Count -gt 0
}

# One `ctest` over the preset, streamed and kept: CTest lists the tests that did not run at the
# end, and a test whose processes gave up waiting for the GPU lock (exit 75, SKIP_RETURN_CODE) is
# one of them. Its LastTest.log is copied to a name of its own, `LastTest-<time>-<pass>.log` beside
# it (tools/lib/CTestLogs.psm1), because the next pass or the next invocation writes the same file.
Import-Module (Join-Path $PSScriptRoot 'lib/CTestLogs.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/NoDriver.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/BuildTree.psm1') -Force
# A process this script starts itself (a bench) inherits this process's quiet error mode, which is
# meant to let a binary the loader stops (a DLL not found) exit with its status instead of raising a
# box nobody answers; whether the inherited mode covers a static import at process start is open
# (T218; docs/subsystems/platform.md). A test does not get this mode: a non-interactive CTest (the
# test presets' `execution.interactiveDebugging: false`) sets its own, 0x0003, and creates every
# test with that; an interactive one creates each with the default mode.
. (Join-Path $PSScriptRoot 'lib/QuietErrorMode.ps1')

# --- what a run writes down (tools/lib/RunRecord.psm1, roadmap T401; docs/ci/run-records.md) ------
#
# Three records for a reader: the `edge: ` lines, the build's `ccache: ` line and the test ledger.
# Nothing decides by them, and none of them can fail a run: what can go wrong in one goes through
# Invoke-BestEffort.
Import-Module (Join-Path $PSScriptRoot 'lib/RunRecord.psm1') -Force

# Runs -bestEffortBody; an error in it is one line on the console and no more. The last program's
# exit code is put back too: package-tests.ps1 and check-no-listeners.ps1 read $LASTEXITCODE after
# `& tools/dev.ps1 build`, and it must be the build's and never a git's or a ccache's asked here. The
# long names are because the body runs in a scope under this one and would see short ones as its own.
function Invoke-BestEffort([string]$bestEffortWhat, [scriptblock]$bestEffortBody) {
  $bestEffortCode = $global:LASTEXITCODE
  try { & $bestEffortBody }
  catch { Write-Host "record: $bestEffortWhat failed, and the run goes on: $("$($_.Exception.Message)" -replace '\s+', ' ')" -ForegroundColor Yellow }
  finally { $global:LASTEXITCODE = $bestEffortCode }
}

function Write-RunEdge([string]$edge, $since = $null, [string]$detail = '') {
  Invoke-BestEffort 'printing an edge line' {
    Write-Host (Format-RunEdge -Edge $edge -Preset $Preset -At (Get-Date) -Since $since -Detail $detail) -ForegroundColor Cyan
  }
}

# One build between its edges: the compiler cache read, the build, the edge, the cache read again.
function Invoke-RecordedBuild([string[]]$buildArgs) {
  $record = Enter-BuildRecord
  $ok = $false
  try { Invoke-BuildWithRepair $buildArgs; $ok = $true }
  finally { Exit-BuildRecord $record $ok }
}

# CCACHE_STATSLOG makes every ccache of this build also write its result to a file of the build's
# own, begun empty each time: the machine's counters move with every other checkout's build. It
# changes neither a compile nor a cache key. A setting the caller had is put back at the end.
function Enter-BuildRecord {
  $record = [pscustomobject]@{ Started = $null; Plan = $null; Before = $null; Log = ''; SavedLog = $env:CCACHE_STATSLOG }
  Invoke-BestEffort 'reading the compiler cache before the build' {
    $record.Plan = Get-CcacheSetup
    if ($record.Plan.Enabled) {
      $log = Join-Path $BuildDir 'ccache-stats.log'
      if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force }
      $record.Before = Get-CcacheStatistics -Plan $record.Plan
      $env:CCACHE_STATSLOG = $log
      $record.Log = $log
    }
  }
  $record.Started = Get-Date
  return $record
}

function Exit-BuildRecord($record, [bool]$ok) {
  Write-RunEdge $(if ($ok) { 'build done' } else { 'build failed' }) $record.Started
  if ($record.Log) { $env:CCACHE_STATSLOG = $record.SavedLog }
  Invoke-BestEffort 'reading the compiler cache after the build' {
    if ($record.Log) {
      $own = Get-CcacheStatistics -Plan $record.Plan -StatsLog $record.Log
      $after = Get-CcacheStatistics -Plan $record.Plan
      Write-Host (Format-CcacheReport -Own $own -Before $record.Before -After $after) -ForegroundColor Cyan
    } elseif ($record.Plan -and -not $record.Plan.Enabled) {
      Write-Host "ccache: off for this build ($($record.Plan.Reason))" -ForegroundColor Cyan
    }
  }
}

# One test run between its edges, and its line in the ledger. The commit is read before the build, as
# the tree the run was asked about; the line is written in a `finally`, so a failed test, an `exit
# 75`, a build that failed first and a Ctrl+C each leave one. A process killed from outside does not.
function Invoke-RecordedTest {
  $script:TestRun = [pscustomobject]@{
    Began = Get-Date; Preset = $Preset; Filter = $Filter; Affected = [bool]$Affected; Base = $Base; Jobs = $Jobs
    NoDriver = [bool]$NoDriver; SkipInvariantGpu = [bool]$SkipInvariantGpu; Case = $CasePattern; Cases = $null; Identity = $null
    Passes = [System.Collections.Generic.List[object]]::new()
  }
  Invoke-BestEffort 'reading the commit for the test ledger' {
    $script:TestRun.Identity = Get-TreeIdentity -Root $Root -Base $(if ($Affected) { $Base } else { '' })
  }
  # The pattern every test executable reads, for this run alone; and with no -Case nothing, whatever the
  # caller's session holds, since a suite run under a pattern left behind would pass on a case or two.
  $savedCase = $env:ENGINE_TEST_CASE
  try {
    $env:ENGINE_TEST_CASE = $CasePattern
    Invoke-Test
  }
  finally {
    $env:ENGINE_TEST_CASE = $savedCase
    Invoke-BestEffort 'adding to the test ledger' {
      Add-LedgerLine -Path (Join-Path $BuildDir 'test-ledger.jsonl') -Line (ConvertTo-TestLedgerLine -Run $script:TestRun -Ended (Get-Date))
      Write-Host "ledger: one line added to build/$Preset/test-ledger.jsonl" -ForegroundColor Cyan
    }
  }
}

# One ctest of the run: entered with no exit code, which is what an interrupted one keeps.
function Enter-TestPass([string]$pass, [datetime]$started) {
  $record = [pscustomobject]@{ Pass = $pass; Started = $started; Seconds = 0.0; Exit = $null; Summary = $null; Log = '' }
  $script:TestRun.Passes.Add($record)
  Write-RunEdge 'tests begun' $null $pass
  return $record
}

function Exit-TestPass($record, [int]$code, $lines) {
  $record.Seconds = ((Get-Date) - $record.Started).TotalSeconds
  $record.Exit = $code
  Invoke-BestEffort 'reading the counts of the test run' { $record.Summary = ConvertFrom-CTestSummary -Lines @($lines) -Exit $code }
  $s = $record.Summary
  $counts = if ($s -and $null -ne $s.Passed) { "$($s.Passed) passed, $($s.Failed) failed, $($s.Skipped) skipped" } else { "no summary, ctest exited $code" }
  Write-RunEdge 'tests done' $record.Started "$($record.Pass): $counts"
}

function Invoke-CTest([string[]]$ctestArgs, [string]$pass) {
  Push-Location $Root
  $lines = @()
  $started = Get-Date
  $record = Enter-TestPass $pass $started
  try {
    & ctest @ctestArgs | Tee-Object -Variable lines | Out-Host
    $code = $LASTEXITCODE
  }
  finally { Pop-Location }
  Exit-TestPass $record $code $lines
  $kept = Save-CTestLog -BuildDir $BuildDir -Pass $pass -Started $started
  if ($kept) { Write-Host "ctest log ($pass): $kept" -ForegroundColor Cyan; $record.Log = Split-Path -Leaf $kept }
  return [pscustomobject]@{ Code = $code; Lines = @($lines); Log = $kept }
}

function Invoke-Test {
  if ($Affected -and $Filter) { throw '-Affected chooses the tests; it cannot be combined with -Filter.' }
  Invoke-Build
  Ensure-Tool ctest
  [void](Set-QuietErrorMode)
  $args = @('--preset', $Preset)
  # What the run selects, in its logs' names: every test, the affected ones, or a filter's.
  $kind = 'all'
  if ($Affected) {
    # After the build, so the module graph is the one this tree configures.
    $result = Get-Affected
    if (-not $result.All) { $args += @('-R', $result.Filter); $kind = 'affected' }
  }
  if ($Filter) { $args += @('-R', $Filter); $kind = 'filter' }
  if ($CaseGiven) {
    $args += @(Get-TestCaseSelection)
    $kind = "$kind-case"
    Write-Host "-Case: '$CasePattern' alone, in the selected tests that run doctest cases" -ForegroundColor Cyan
  }
  # On the command line it wins over a test preset's `execution.jobs`; absent, the preset decides
  # (the Windows presets name none, so an author's run is serial as before).
  if ($Jobs -gt 0) { $args += @('-j', "$Jobs") }
  # A run that skipped a test must not read as a pass, so it ends with 75 and says which
  # (docs/subsystems/gpu_lock.md, "A wait is bounded"); a failure in either run below fails the whole.
  $runs = @()
  # The author's no-driver form: the five for the whole run, both passes included, and put back
  # whatever happens (the variables are this pwsh process's, so the caller's session gets them back).
  if ($NoDriver) { Write-Host "-NoDriver: no Vulkan driver to find and the GPU lock's switch at 0 for the whole run; every GPU case skips and nothing waits for the lock" -ForegroundColor Cyan }
  $noDriverSaved = Enter-NoDriver -BuildDir $BuildDir -When ([bool]$NoDriver) -DropChains $true
  try {
  if ($SkipInvariantGpu -and (Test-OffConfiguration)) {
    # The libraries labelled `config_invariant` are the same code in every configuration (the
    # configure-time check in engine_module_tests and the lint's config-invariant-conditional
    # rule hold them to it), so their GPU cases ran in the all-on suite and need not run here.
    # Their CPU cases still do: with no Vulkan driver to find, every GPU case skips the way it
    # does on a hosted runner with no GPU, and no device means no GPU lock. First, so that the
    # main run's LastTest.log is the one the build tree keeps.
    Write-Host "-SkipInvariantGpu: $Preset leaves capabilities out; the config_invariant tests run with no Vulkan driver, then the rest" -ForegroundColor Cyan
    # The pass holds the GPU chains, unless the whole run is the -NoDriver form (NoDriver.psm1).
    $saved = Enter-NoDriver -BuildDir $BuildDir -DropChains ([bool]$NoDriver)
    try { $runs += Invoke-CTest ($args + @('-L', '^config_invariant$')) "$kind-invariant-no-driver" }
    finally { Exit-NoDriver $saved }
    $runs += Invoke-CTest ($args + @('-LE', '^config_invariant$')) "$kind-rest"
  } else {
    if ($SkipInvariantGpu) { Write-Host "-SkipInvariantGpu: $Preset is an all-on configuration; nothing skipped" -ForegroundColor Cyan }
    $runs += Invoke-CTest $args $kind
  }
  }
  finally { Exit-NoDriver $noDriverSaved }
  $lines = @($runs | ForEach-Object { $_.Lines })
  $code = @($runs | Where-Object { $_.Code -ne 0 } | Select-Object -First 1 | ForEach-Object { $_.Code })
  $code = if ($code.Count -gt 0) { $code[0] } else { 0 }
  $skipped = @($lines | ForEach-Object { if ("$_" -match '^\s*\d+ - (\S+) \(Skipped\)') { $Matches[1] } })
  # Said before a failure is thrown: whether the case asked for is what failed is in these lines.
  $ranCase = $true
  if ($CaseGiven) {
    $verdict = Get-TestCaseVerdict -Log $runs[0].Log -Pattern $CasePattern
    $script:TestRun.Cases = $verdict.Cases
    $ranCase = $verdict.Ok
    $verdict.Lines | ForEach-Object { Write-Host $_ -ForegroundColor $(if ($ranCase) { 'Cyan' } else { 'Red' }) }
  }
  if ($code -ne 0) { throw "tests failed ($code)" }
  # CTest is content with a test that ran nothing, and with a selection of no test: this is not.
  if (-not $ranCase) { throw "no case ran: -Case '$CasePattern' matched none in the tests selected" }
  if ($Affected) { Show-MinimalOwed }
  if ($skipped.Count -gt 0) {
    Write-Host ("{0} test(s) did not run: their processes gave up waiting for the machine-wide GPU lock ({1}). " -f $skipped.Count, ($skipped -join ', ')) -ForegroundColor Yellow
    # CTest keeps a skipped test's output out of the console; the line that says how long it
    # waited and for whom is in the log, and it is the line a reader needs: every pass's, each
    # kept under its own name.
    foreach ($log in @($runs | ForEach-Object { $_.Log } | Where-Object { $_ })) {
      Select-String -LiteralPath $log -Pattern 'gpu-lock: gave up waiting' | ForEach-Object { Write-Host "  $($_.Line)" -ForegroundColor Yellow }
    }
    Write-Host 'Nothing failed. Run them again when the lock is free: tools/gpu-lock.ps1 status says who has it.' -ForegroundColor Yellow
    exit 75
  }
}

function Invoke-Bench {
  Invoke-Build
  [void](Set-QuietErrorMode)
  $exes = Get-ChildItem -Path $BuildDir -Recurse -File |
    Where-Object { $_.Name -match '^engine_.+_bench(\.exe)?$' -and $_.FullName -notmatch '[\\/]_deps[\\/]' }
  if (-not $exes) { throw 'no bench executables found; is ENGINE_BUILD_BENCH on?' }
  $outDir = Join-Path $BuildDir 'bench'
  New-Item -ItemType Directory -Force -Path $outDir | Out-Null
  foreach ($exe in $exes) {
    $module = $exe.BaseName -replace '^engine_', '' -replace '_bench$', ''
    $benchArgs = @("--json=$(Join-Path $outDir "$module.jsonl")")
    if ($Filter) { $benchArgs += "--filter=$Filter" }
    # Per executable rather than once around the loop: each holds the lock for exactly the run it
    # measures, and another agent waiting for the GPU gets it between two modules rather than after
    # all of them. What each run measured under is in its own JSON header either way.
    if ($GpuLock) { $benchArgs += '--gpu-lock' }
    Write-Host "== $module" -ForegroundColor Cyan
    & $exe.FullName @benchArgs
    if ($LASTEXITCODE -ne 0) { throw "bench $module failed ($LASTEXITCODE)" }
  }
  Write-Host "results: $outDir"
}

function Invoke-Lint {
  & (Join-Path $PSScriptRoot 'lint.ps1') -Root $Root
  if ($LASTEXITCODE -ne 0) { throw "lint failed ($LASTEXITCODE)" }
  # And the licence check (ADR-0014), with the preset's fetched sources when it has been configured.
  $licenseArgs = @{ Root = $Root }
  if (Test-Path -LiteralPath (Join-Path $BuildDir '_deps')) { $licenseArgs.BuildDir = $BuildDir }
  & (Join-Path $PSScriptRoot 'license-check.ps1') @licenseArgs
  if ($LASTEXITCODE -ne 0) { throw "license check failed ($LASTEXITCODE)" }
}

function Invoke-Docs {
  & (Join-Path $PSScriptRoot 'docs-check.ps1') -Root $Root
  if ($LASTEXITCODE -ne 0) { throw "docs-check failed ($LASTEXITCODE)" }
}

function Invoke-Format {
  # Visual Studio's own clang-format, when PATH has none: the developer environment puts its LLVM
  # directory first.
  if ($IsWin -and -not (Get-Command clang-format -ErrorAction SilentlyContinue)) { Import-VsDevEnvironment }
  Ensure-Tool clang-format
  # The pinned major, refused otherwise with one line (tools/lib/Format.psm1): another major
  # rewraps files nobody touched.
  Import-Module (Join-Path $PSScriptRoot 'lib/Format.psm1') -Force
  $exe = (Get-Command clang-format -CommandType Application | Select-Object -First 1).Source
  $verdict = Get-ClangFormatVerdict -VersionText "$(& $exe --version 2>&1 | Select-Object -First 1)" -Path $exe
  if (-not $verdict.Ok) { [Console]::Error.WriteLine($verdict.Message); exit 1 }
  $files = Get-ChildItem -Path $Root -Recurse -Include *.h, *.hpp, *.cpp, *.inl -File |
    Where-Object { $_.FullName -notmatch '[\\/](build|third_party|_deps)[\\/]' }
  foreach ($f in $files) { & $exe -i --style=file $f.FullName }
  Write-Host "formatted $($files.Count) files"
}

function Show-Modules {
  $json = Join-Path $BuildDir 'modules.json'
  if (-not (Test-Path $json)) { Invoke-Configure }
  Get-Content $json
}

# Both no-driver forms are refused in an elevated shell (Get-NoDriverRefusal, roadmap T402). Asked
# here and not in Invoke-Test, so that the answer comes before the developer environment, the build
# and anything a test run writes down about itself. Enter-NoDriver asks again, and no run gets past
# it. Exit 2, nothing ran: no other end of this script has that code (1 a failure, 75 the GPU lock).
if ($Command -eq 'test' -and ($NoDriver -or ($SkipInvariantGpu -and (Test-OffConfiguration)))) {
  $refused = Get-NoDriverRefusal
  if ($refused) { [Console]::Error.WriteLine($refused); exit 2 }
}

if ($IsWin) { Import-VsDevEnvironment }

switch ($Command) {
  'configure' { Invoke-Configure }
  'build'     { Invoke-Build }
  'test'      { Invoke-RecordedTest }
  'affected'  { Show-Affected }
  'bench'     { Invoke-Bench }
  'lint'      { Invoke-Lint }
  'docs'      { Invoke-Docs }
  'format'    { Invoke-Format }
  'modules'   { Show-Modules }
  'clean'     { if (Test-Path $BuildDir) { Remove-Item -Recurse -Force $BuildDir; Write-Host "removed $BuildDir" } }
}
