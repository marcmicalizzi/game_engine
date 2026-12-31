#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Tests for the Linux build's volume sweep: tools/lib/LinuxVolumes.psm1 and `tools/linux-build.ps1
  -Prune [-Stale]` over it. Runs under CTest as `tools.linux_build`, and under Invoke-Pester.

.DESCRIPTION
  Which volumes a sweep removes is a pure function of the volumes (names, labels, sizes), the
  repository's checkouts (present, main, locked, merged, dirty) and the containers holding volumes,
  so every case writes a machine down and checks the verdicts. **Nothing here talks to a Docker
  daemon**: every case that runs the script stops before docker is asked anything, at argument
  validation, and runs with DOCKER_HOST pointed at a port nobody listens on, so that a validation
  that regressed fails on the daemon's line instead of reaching one. Nor does anything talk to
  the GPU server: remote-build.ps1's reach step is held to a listener of the test's own on loopback.

      pwsh tools/linux-build.Tests.ps1
      Invoke-Pester tools/linux-build.Tests.ps1

  The same checks run either way: under Pester each one is an It, otherwise each prints a line and
  the exit status says whether all passed.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'lib/TestChild.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib/TestCase.psm1') -Force   # before LinuxVolumes, which uses it too
Import-Module (Join-Path $PSScriptRoot 'lib/LinuxVolumes.psm1') -Force
$buildScript = Join-Path $PSScriptRoot 'linux-build.ps1'

# Results are collected through the caller's scope rather than $script:, so the file behaves the
# same whether pwsh runs it or Pester dot-sources it.
$results = New-Object System.Collections.Generic.List[object]
function Test-That([string]$what, [scriptblock]$condition) {
  $ok = $false
  $detail = $null
  try { $ok = [bool](& $condition) } catch { $detail = $_.Exception.Message }
  $ok = Confirm-TestChild $ok
  $child = if ($ok) { @() } else { @(Get-TestChildReport) }
  $results.Add([pscustomobject]@{ What = $what; Ok = $ok; Detail = $detail; Child = $child })
}

function Find-Verdict([object[]]$verdicts, [string]$name) { @($verdicts | Where-Object { $_.Name -eq $name })[0] }

# --- a machine, written down -----------------------------------------------------------------------
#
# The main checkout and its worktrees, one for each rule. Roots are spelt the way linux-build.ps1's
# $Root is on Windows; the decision is pure string work, so the cases hold on Linux too.

$main = 'D:\work\engine'
function Get-Worktree([string]$name) { "D:\work\engine\.claude\worktrees\$name" }

function New-Vol([string]$role, [string]$root, [switch]$Labelled, [string]$Size = '1GB') {
  $labels = if ($Labelled) { Get-VolumeLabels -Role $role -Root $root } else { $null }
  return New-VolumeFact -Name (Get-CheckoutVolumeName -Role $role -Root $root) -Labels $labels -Size $Size
}

$roots = @{
  merged = Get-Worktree 'agent-merged'; unmerged = Get-Worktree 'agent-unmerged'
  locked = Get-Worktree 'agent-locked'; dirty = Get-Worktree 'agent-dirty'
  prunable = Get-Worktree 'agent-prunable'; held = Get-Worktree 'agent-held'
  detached = Get-Worktree 'agent-detached'; current = Get-Worktree 'agent-current'
  vanished = Get-Worktree 'agent-removed-and-pruned'; foreign = 'E:\elsewhere\engine-clone'
  slashes = Get-Worktree 'agent-git-spelling'; rebased = Get-Worktree 'agent-rebased'
}

$checkouts = @(
  (New-CheckoutFact -Root $main -IsMain -Branch 'main' -Head 'aaaa1111'),
  (New-CheckoutFact -Root $roots.merged -Branch 'worktree-agent-merged' -Merged $true),
  (New-CheckoutFact -Root $roots.unmerged -Branch 'worktree-agent-unmerged' -Merged $false),
  (New-CheckoutFact -Root $roots.locked -Branch 'worktree-agent-locked' -Merged $true -Locked $true -LockReason 'claude agent agent-locked (pid 1)'),
  (New-CheckoutFact -Root $roots.dirty -Branch 'worktree-agent-dirty' -Merged $true -Dirty $true),
  (New-CheckoutFact -Root $roots.prunable -Branch 'worktree-agent-prunable' -Present $false),
  (New-CheckoutFact -Root $roots.held -Branch 'worktree-agent-held' -Merged $true),
  (New-CheckoutFact -Root $roots.detached -Head '0123456789abcdef' -Merged $true),
  (New-CheckoutFact -Root $roots.current -Branch 'worktree-agent-current' -Merged $true),
  (New-CheckoutFact -Root $roots.rebased -Branch 'worktree-agent-rebased' -Merged $true -MergedByPatch $true),
  # git's own spelling, forward slashes: an unlabelled volume must still be found by its id.
  (New-CheckoutFact -Root ($roots.slashes -replace '\\', '/') -Branch 'worktree-agent-git-spelling' -Merged $false),
  # Roots only a label names: one gone from disk, one another clone's live checkout.
  (New-CheckoutFact -Root $roots.vanished -Listed $false -Present $false),
  (New-CheckoutFact -Root $roots.foreign -Listed $false -Present $true)
)

$orphanId = Get-ShortHash 'd:\work\engine\.claude\worktrees\agent-long-gone'
$volumes = @(
  (New-Vol src $main), (New-Vol deps $main),
  (New-Vol src $roots.merged -Labelled -Size '2.3GB'), (New-Vol deps $roots.merged -Labelled -Size '966MB'),
  (New-Vol src $roots.unmerged -Labelled), (New-Vol src $roots.locked -Labelled), (New-Vol src $roots.dirty),
  (New-Vol src $roots.prunable), (New-Vol src $roots.held -Labelled), (New-Vol src $roots.detached),
  (New-Vol src $roots.current -Labelled), (New-Vol src $roots.slashes), (New-Vol deps $roots.vanished -Labelled -Size '1.608GB'),
  (New-Vol src $roots.foreign -Labelled),
  (New-Vol src $roots.rebased -Labelled),
  (New-VolumeFact -Name "engine-linux-src-$orphanId" -Size '3.1GB'),
  (New-VolumeFact -Name "engine-linux-deps-$orphanId" -Size '1.2GB'),
  # Never anything a sweep may list: the shared cache (labelled and not), buildx's state, another
  # project's build volume, and a name that only starts like ours.
  (New-VolumeFact -Name 'engine-linux-fetch-cache' -Labels (Get-VolumeLabels -Role fetch-cache) -Size '936.8MB'),
  (New-VolumeFact -Name 'engine-linux-fetch-cache' -Size '936.8MB'),
  (New-VolumeFact -Name 'buildx_buildkit_desktop-linux_state' -Size '12GB'),
  (New-VolumeFact -Name 'sched-server-build' -Size '4GB'),
  (New-VolumeFact -Name 'engine-linux-src-notacheckout' -Size '1GB')
)
$holders = ConvertFrom-ContainerMounts -Lines @(
  "engine-linux-0123456789ab-4242-linux-clang-debug|running|$(Get-CheckoutVolumeName -Role src -Root $roots.held),engine-linux-fetch-cache"
)

$verdicts = Get-VolumeVerdict -Volumes $volumes -Checkouts $checkouts -Holders $holders -CurrentRoot $roots.current
$keepUnknown = Get-VolumeVerdict -Volumes $volumes -Checkouts $checkouts -Holders $holders -CurrentRoot $roots.current -KeepUnknown

function Get-V([string]$role, [string]$root) { Find-Verdict $verdicts (Get-CheckoutVolumeName -Role $role -Root $root) }

# --- the stale rule ----------------------------------------------------------------------------------

Test-That 'a worktree gone from disk (git still lists it, prunable): stale' {
  $v = Get-V src $roots.prunable; $v.Stale -and $v.Reason -match 'no checkout there' -and $v.Root -eq $roots.prunable
}
Test-That 'a labelled volume whose root is gone and no longer listed: stale, its root named from the label' {
  $v = Get-V deps $roots.vanished; $v.Stale -and $v.Labelled -and $v.Root -eq $roots.vanished
}
Test-That 'a merged worktree, unlocked and clean: both volumes stale, the branch named' {
  $s = Get-V src $roots.merged; $d = Get-V deps $roots.merged
  $s.Stale -and $d.Stale -and $s.Reason -match 'worktree-agent-merged is merged into main'
}
Test-That 'a merged worktree on a detached HEAD: stale, the commit named' {
  $v = Get-V src $roots.detached; $v.Stale -and $v.Reason -match 'detached HEAD 01234567'
}
Test-That 'a worktree whose commits main holds by patch (a rebase merge): stale, and the reason says so' {
  $v = Get-V src $roots.rebased; $v.Stale -and $v.Reason -match 'worktree-agent-rebased is in main as rebased commits'
}
Test-That 'the main checkout: kept' {
  $s = Get-V src $main; $d = Get-V deps $main
  -not $s.Stale -and -not $d.Stale -and $s.Reason -eq 'the main checkout' -and $s.Root -eq $main
}
Test-That 'an unmerged worktree: kept' {
  $v = Get-V src $roots.unmerged; -not $v.Stale -and $v.Reason -match 'has commits main does not'
}
Test-That 'a merged worktree that is locked (a live agent''s): kept, the lock''s reason shown' {
  $v = Get-V src $roots.locked; -not $v.Stale -and $v.Reason -match 'locked \(claude agent'
}
Test-That 'a merged worktree with uncommitted changes: kept' {
  $v = Get-V src $roots.dirty; -not $v.Stale -and $v.Reason -match 'uncommitted'
}
Test-That 'a volume a running container holds: kept, the container named, whatever its checkout' {
  $v = Get-V src $roots.held
  -not $v.Stale -and $v.Reason -match 'in use by engine-linux-0123456789ab-4242-linux-clang-debug \(running\)'
}
Test-That 'the checkout running the sweep: kept, even merged' {
  $v = Get-V src $roots.current; -not $v.Stale -and $v.Reason -match 'running this sweep'
}
Test-That 'a live checkout this repository does not list (another clone): kept' {
  $v = Get-V src $roots.foreign; -not $v.Stale -and $v.Reason -match 'does not list'
}
Test-That 'an unlabelled volume is found by its id even when git spelt the root with forward slashes' {
  $v = Get-V src $roots.slashes; -not $v.Stale -and $v.Root -and $v.Reason -match 'has commits main does not'
}
Test-That 'an unlabelled volume whose id is no checkout''s: an unknown checkout, stale by default' {
  $s = Find-Verdict $verdicts "engine-linux-src-$orphanId"; $d = Find-Verdict $verdicts "engine-linux-deps-$orphanId"
  $s.Stale -and $d.Stale -and $null -eq $s.Root -and $s.Reason -match 'unknown checkout'
}
Test-That 'and kept with -KeepUnknown, which changes nothing else' {
  $s = Find-Verdict $keepUnknown "engine-linux-src-$orphanId"
  $others = @($keepUnknown | Where-Object { $_.Name -notmatch $orphanId })
  $before = @($verdicts | Where-Object { $_.Name -notmatch $orphanId })
  -not $s.Stale -and $s.Reason -match 'KeepUnknown' -and
    (($others | ForEach-Object { "$($_.Name)=$($_.Stale)" }) -join ';') -eq (($before | ForEach-Object { "$($_.Name)=$($_.Stale)" }) -join ';')
}
Test-That 'the fetch cache, buildx, other projects and look-alike names are never listed' {
  $names = @($verdicts | ForEach-Object { $_.Name })
  -not ($names -contains 'engine-linux-fetch-cache') -and -not ($names -contains 'buildx_buildkit_desktop-linux_state') -and
    -not ($names -contains 'sched-server-build') -and -not ($names -contains 'engine-linux-src-notacheckout')
}
Test-That 'every checkout volume gets exactly one verdict' {
  $verdicts.Count -eq 17 -and @($verdicts | Select-Object -ExpandProperty Name -Unique).Count -eq 17
}
Test-That 'exactly the stale set is stale' {
  $stale = @($verdicts | Where-Object Stale | ForEach-Object { $_.Name } | Sort-Object)
  $want = @((Get-CheckoutVolumeName src $roots.merged), (Get-CheckoutVolumeName deps $roots.merged),
            (Get-CheckoutVolumeName src $roots.detached), (Get-CheckoutVolumeName src $roots.prunable), (Get-CheckoutVolumeName src $roots.rebased),
            (Get-CheckoutVolumeName deps $roots.vanished), "engine-linux-src-$orphanId", "engine-linux-deps-$orphanId") | Sort-Object
  ($stale -join ',') -eq ($want -join ',')
}
Test-That 'a volume whose checkout was never examined is kept, not guessed about' {
  $odd = New-Vol src 'Q:\never\examined' -Labelled
  $v = (Get-VolumeVerdict -Volumes @($odd) -Checkouts $checkouts)[0]
  -not $v.Stale -and $v.Reason -match 'not examined'
}
Test-That 'no volumes, no verdicts' { $none = Get-VolumeVerdict -Volumes @() -Checkouts $checkouts; $none.Count -eq 0 -and $none -is [array] }
Test-That 'the base is named in the reason' {
  $v = (Get-VolumeVerdict -Volumes @((New-Vol src $roots.merged -Labelled)) -Checkouts $checkouts -Base 'origin/main')[0]
  $v.Stale -and $v.Reason -match 'merged into origin/main'
}

# --- -Prune without -Stale -----------------------------------------------------------------------------

Test-That '-Prune names exactly this checkout''s two volumes, labelled or not' {
  $own = Get-OwnVolumeVerdict -Volumes $volumes -Root $roots.merged
  $names = @($own | ForEach-Object { $_.Name } | Sort-Object)
  $own.Count -eq 2 -and ($own | Where-Object { -not $_.Stale }).Count -eq 0 -and
    ($names -join ',') -eq ((@((Get-CheckoutVolumeName deps $roots.merged), (Get-CheckoutVolumeName src $roots.merged)) | Sort-Object) -join ',')
}
Test-That 'and keeps one a container holds' {
  $own = Get-OwnVolumeVerdict -Volumes $volumes -Root $roots.held -Holders $holders
  $own.Count -eq 1 -and -not $own[0].Stale -and $own[0].Reason -match 'in use by'
}

# --- the pieces it rests on -------------------------------------------------------------------------

Test-That 'the volume id is the one the script has always used (D:\work\engine -> 89e4adbf589b)' {
  # The hash of a root's spelling, pinned on a neutral root (T175: no path of the machine in the
  # tree). The same function gave the development machine's main checkout the id its volumes have
  # carried since 2026-10-07 (engine-linux-*-049fb17c077a). If this changes, every unlabelled
  # volume on every machine becomes an unknown checkout.
  (Get-CheckoutVolumeId 'D:\work\engine') -eq '89e4adbf589b' -and
    (Get-CheckoutVolumeId 'd:\WORK\engine') -eq '89e4adbf589b'
}
Test-That 'a checkout volume''s labels name its root, its role, its scope and a UTC time' {
  $l = Get-VolumeLabels -Role deps -Root $main -Created ([DateTime]::new(2026, 10, 7, 12, 30, 5, [DateTimeKind]::Utc))
  $l['engine.root'] -eq $main -and $l['engine.role'] -eq 'deps' -and $l['engine.scope'] -eq 'checkout' -and
    $l['engine.created'] -eq '2026-10-07T12:30:05Z'
}
Test-That 'the fetch cache is labelled shared and names no checkout' {
  $l = Get-VolumeLabels -Role fetch-cache
  $l['engine.scope'] -eq 'shared' -and $l['engine.role'] -eq 'fetch-cache' -and -not $l.Contains('engine.root')
}
Test-That 'the porcelain parser: main first, branches short, detached, locked with its reason, prunable' {
  $w = ConvertFrom-WorktreePorcelain -Lines @(
    'worktree D:/work/engine', 'HEAD aaaa', 'branch refs/heads/main', '',
    'worktree D:/work/engine/.claude/worktrees/a', 'HEAD bbbb', 'branch refs/heads/worktree-a',
    'locked claude agent a (pid 7)', '',
    'worktree D:/work/engine/.claude/worktrees/b', 'HEAD cccc', 'detached', 'prunable gitdir file points to non-existent location', '')
  $w.Count -eq 3 -and $w[0].IsMain -and $w[0].Branch -eq 'main' -and -not $w[1].IsMain -and
    $w[1].Branch -eq 'worktree-a' -and $w[1].Locked -and $w[1].LockReason -eq 'claude agent a (pid 7)' -and
    $null -eq $w[2].Branch -and $w[2].Head -eq 'cccc' -and $w[2].Prunable -and $w[2].Path -eq 'D:/work/engine/.claude/worktrees/b'
}
Test-That 'the parser takes CRLF and a missing final blank line' {
  $w = ConvertFrom-WorktreePorcelain -Lines @("worktree /src/engine`r", "HEAD dddd`r", "branch refs/heads/main`r")
  $w.Count -eq 1 -and $w[0].Path -eq '/src/engine' -and $w[0].Branch -eq 'main'
}
Test-That 'container mounts: each volume maps to every container holding it, with its state' {
  $h = ConvertFrom-ContainerMounts -Lines @('a|running|v1,engine-linux-fetch-cache', 'b|exited|v1', 'c|running|', 'garbage')
  $h['v1'] -eq 'a (running), b (exited)' -and $h['engine-linux-fetch-cache'] -eq 'a (running)' -and $h.Count -eq 2
}
Test-That 'docker''s decimal sizes parse, and an unknown one is $null' {
  (ConvertFrom-DockerSize '1.608GB') -eq 1.608e9 -and (ConvertFrom-DockerSize '0B') -eq 0 -and
    (ConvertFrom-DockerSize '35.4kB') -eq 35400 -and (ConvertFrom-DockerSize '218MB') -eq 218e6 -and
    $null -eq (ConvertFrom-DockerSize 'N/A') -and $null -eq (ConvertFrom-DockerSize '')
}
Test-That 'sizes print in docker''s units' {
  (Format-DockerSize 568e9) -eq '568GB' -and (Format-DockerSize 1.608e9) -eq '1.61GB' -and (Format-DockerSize 0) -eq '0B'
}
Test-That 'a verdict prints as one line: action, name, size, checkout or "unknown checkout", reason' {
  $line = Format-VolumeVerdict (Find-Verdict $verdicts "engine-linux-src-$orphanId")
  $line -match "^stale\s+engine-linux-src-$orphanId\s+3\.1GB\s+unknown checkout\s+-- unknown checkout" -and $line -notmatch "`n"
}
Test-That 'a git-spelt root becomes the spelling $Root has' {
  $r = ConvertTo-CheckoutRoot (Join-Path $PSScriptRoot '..')
  $r -eq (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
}

# --- the compiler cache: the containers' half -----------------------------------------------------------
#
# docs/ci/local-linux.md, "The compiler cache". What a build container is given, and the order of
# build, statistics and exit in the script it runs, checked as data.

Test-That 'the compiler cache is a machine-wide volume at /ccache, labelled shared, naming no checkout' {
  $v = Get-SharedVolume ccache
  $l = Get-VolumeLabels -Role ccache
  $v.Name -eq 'engine-linux-ccache' -and $v.Mount -eq '/ccache' -and $l['engine.scope'] -eq 'shared' -and
    $l['engine.role'] -eq 'ccache' -and -not $l.Contains('engine.root')
}
Test-That 'and a sweep never lists it, labelled or not' {
  $machine = @($volumes) + @(
    (New-VolumeFact -Name 'engine-linux-ccache' -Labels (Get-VolumeLabels -Role ccache) -Size '12GB'),
    (New-VolumeFact -Name 'engine-linux-ccache' -Size '12GB'))
  $v = Get-VolumeVerdict -Volumes $machine -Checkouts $checkouts -Holders $holders -CurrentRoot $roots.current
  $own = Get-OwnVolumeVerdict -Volumes $machine -Root $roots.current -Holders $holders
  -not (@($v) + @($own) | Where-Object { $_.Name -eq 'engine-linux-ccache' }) -and @($v).Count -eq 17
}
$runArgs = Get-BuildContainerArgs -SrcVolume 'engine-linux-src-0123456789ab' -DepsVolume 'engine-linux-deps-0123456789ab' -RoleLabel 'engine.linux-build' -Role build
$joined = $runArgs -join ' '
Test-That 'a build container mounts its checkout''s two volumes and the machine''s two' {
  $joined -match '-v engine-linux-src-0123456789ab:/src ' -and $joined -match '-v engine-linux-deps-0123456789ab:/deps ' -and
    $joined -match '-v engine-linux-fetch-cache:/fetch ' -and $joined -match '-v engine-linux-ccache:/ccache '
}
Test-That 'T297: a build container and a shell have an init, which reaps what a killed process leaves' {
  $shell = Get-BuildContainerArgs -SrcVolume s -DepsVolume d -RoleLabel l -Role shell
  @($runArgs -ceq '--init').Count -eq 1 -and @($shell -ceq '--init').Count -eq 1
}
Test-That 'with the cache''s directory and its 30 GB limit, and the cache on' {
  $joined -match '-e CCACHE_DIR=/ccache( |$)' -and $joined -match '-e CCACHE_MAXSIZE=30G( |$)' -and
    $joined -notmatch 'CCACHE_DISABLE' -and $joined -notmatch '--network' -and (Get-CcacheMaxSize) -eq '30G'
}
Test-That 'ENGINE_CCACHE=0 runs the compiler directly, and -Offline still takes the network away' {
  $off = (Get-BuildContainerArgs -SrcVolume s -DepsVolume d -RoleLabel l -Role build -NoCcache -Offline) -join ' '
  $off -match '-e CCACHE_DISABLE=1' -and $off -match '--network none' -and $off -match '-v engine-linux-ccache:/ccache' -and
    $off -notmatch 'ENGINE_SHADER_CACHE'
}
Test-That 'ENGINE_SHADER_CACHE=0 reaches the meter in the container, and the shader cache is on otherwise' {
  $off = (Get-BuildContainerArgs -SrcVolume s -DepsVolume d -RoleLabel l -Role build -NoShaderCache) -join ' '
  $off -match '-e ENGINE_SHADER_CACHE=0( |$)' -and $off -notmatch 'CCACHE_DISABLE' -and $joined -notmatch 'ENGINE_SHADER_CACHE'
}
$presetScript = Get-PresetScript -Name 'linux-clang-debug' -Jobs 8 -Test -Filter 'flora|docs' -FetchCacheArgs '-DENGINE_FETCH_CACHE=/fetch'
$lines = @($presetScript -split "`n")
function Find-Line([string]$pattern) { for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i] -match $pattern) { return $i } }; return -1 }
Test-That 'the configure line names ccache as the C and C++ launcher, turns precompiled headers off, beside the fetch cache' {
  $c = $lines[(Find-Line '^cmake --preset ')]
  $c -match '-DCMAKE_C_COMPILER_LAUNCHER=ccache( |$)' -and $c -match '-DCMAKE_CXX_COMPILER_LAUNCHER=ccache( |$)' -and
    $c -match '-DENGINE_FETCH_CACHE=/fetch' -and $c -match '-DFETCHCONTENT_BASE_DIR=/deps/linux-clang-debug' -and $c -match '-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON( |$)'
}
Test-That 'and the shader compile cache''s store, a directory of the compiler cache''s volume' {
  $c = $lines[(Find-Line '^cmake --preset ')]
  $c -match '-DENGINE_SHADER_CACHE_DIR=/ccache/engine-shaders( |$)' -and (Get-ShaderCacheDir) -eq '/ccache/engine-shaders' -and
    (Get-ShaderCacheDir).StartsWith((Get-SharedVolume ccache).Mount + '/')
}
Test-That 'the counters are read on both sides of the build, and the two lines printed after it' {
  $before = Find-Line '^ccache_snapshot /tmp/ccache.before$'
  $build = Find-Line '^cmake --build --preset linux-clang-debug -j 8 -- -k 0 \|\| build_status=\$\?$'
  $after = Find-Line '^ccache_snapshot /tmp/ccache.after$'
  $report = Find-Line '^ccache_report /tmp/ccache.before /tmp/ccache.after$'
  $before -gt (Find-Line '^cmake --preset ') -and $build -gt $before -and $after -gt $build -and $report -gt $after
}
Test-That 'a failed build still ends the run with its status, after the statistics and before the tests' {
  $exit = Find-Line '^if \[ "\$build_status" -ne 0 \]; then exit "\$build_status"; fi$'
  $exit -gt (Find-Line '^ccache_report ') -and $exit -lt (Find-Line '^exec ctest --preset linux-clang-debug -R "\$\{1:\?\}"$') -and
    $lines[0] -eq 'set -eo pipefail'
}
Test-That 'the statistics are a difference of counters, never a zeroing of the machine''s' {
  $presetScript -match 'ccache --print-stats' -and $presetScript -notmatch 'ccache (-z|--zero-stats)' -and $presetScript -match "grep -m1 'Cache size'"
}
Test-That '-Rebuild removes the preset''s tree but ninja''s two records first, and without -Test there is no ctest' {
  $s = Get-PresetScript -Name 'linux-gcc-release' -Rebuild -FetchCacheArgs 'x'
  $s -match "(?m)^if \[ -d /src/build/linux-gcc-release \]; then find /src/build/linux-gcc-release -mindepth 1 -maxdepth 1 ! -name \.ninja_log ! -name \.ninja_deps -exec rm -rf \{\} \+; fi$" -and
    $s -notmatch 'rm -rf /src/build/linux-gcc-release\b' -and $s -notmatch 'ctest'
}
Test-That 'without -Rebuild nothing is removed' {
  $s = Get-PresetScript -Name 'linux-gcc-release' -FetchCacheArgs 'x'
  $s -notmatch 'find /src/build' -and $s -notmatch 'rm -rf'
}
# T288: a preset built too seldom for the shared cache to keep it compiles into a share of its own,
# set before the configure and both snapshots, and only with -CcacheShares (ENGINE_CCACHE_SHARES=1).
Test-That 'with -CcacheShares a preset that has a share compiles into it from the first line after set -e' {
  $s = @((Get-PresetScript -Name 'linux-clang-asan' -FetchCacheArgs 'x' -CcacheShares) -split "`n")
  $s[1] -eq 'export CCACHE_DIR=/ccache/shares/linux-clang-asan CCACHE_MAXSIZE=2G' -and
    (Get-CcacheShare -Name 'linux-clang-no-ecs').Dir -eq '/ccache/shares/linux-clang-no-ecs' -and
    (Get-CcacheShare -Name 'linux-clang-no-ecs').Dir.StartsWith((Get-SharedVolume ccache).Mount + '/shares/')
}
Test-That 'a preset with no share, or any preset without -CcacheShares, keeps the shared cache' {
  $daily = Get-PresetScript -Name 'linux-clang-debug' -FetchCacheArgs 'x' -CcacheShares
  $off = Get-PresetScript -Name 'linux-clang-asan' -FetchCacheArgs 'x'
  $viaRun = (Get-PresetRunArgs -ContainerName c -BuildContainerArgs @() -Image i -Name 'linux-clang-asan' -FetchCacheArgs 'x' -CcacheShares) -join ' '
  $daily -notmatch 'export CCACHE_DIR' -and $off -notmatch 'export CCACHE_DIR' -and $null -eq (Get-CcacheShare -Name 'linux-clang-debug') -and
    $viaRun -match 'export CCACHE_DIR=/ccache/shares/linux-clang-asan '
}
# T288, batch 100 (the owner, 2026-12-19): the shares are on unless ENGINE_CCACHE_SHARES is 0, and
# linux-build.ps1 asks Test-CcacheSharesOn with that variable, so an unset variable is the shares.
Test-That 'the shares are on unless ENGINE_CCACHE_SHARES is 0, and linux-build.ps1 asks that' {
  $line = @(Get-Content -LiteralPath $buildScript | Where-Object { $_ -match '-CcacheShares:' })
  (Test-CcacheSharesOn $null) -and (Test-CcacheSharesOn '') -and (Test-CcacheSharesOn '1') -and
    -not (Test-CcacheSharesOn '0') -and $line.Count -eq 1 -and
    $line[0] -match '-CcacheShares:\(Test-CcacheSharesOn \$env:ENGINE_CCACHE_SHARES\)'
}

# --- the test filter reaches CTest as one argument (roadmap T299) ------------------------------------
#
# Until 2026-12-05 the filter was spliced into the container's bash script between single quotes, so
# a filter holding a quote ended the quoting and the rest ran as commands, and the run's status was
# the last command's. The cases are over the argument list the tool hands docker, as text: nothing
# here starts docker or a shell. The container's bash is stood in for by a reader of the shell's
# grammar that runs nothing: it splits a command list the way bash would (quotes, backslashes,
# separators) and reports anything bash would act on beyond plain words.

function ConvertFrom-ShellText([string]$Text, [string[]]$Positional = @()) {
  <# The commands bash would run for $Text, each as its words after quote removal, with $0..$9 and
     ${0}..${9} expanded from $Positional; and in Other everything else bash would act on (a command
     or other substitution, an unquoted expansion, which bash splits and globs, a redirection, a
     subshell, a comment, an unterminated quote). Nothing is run. #>
  $st = @{ Words = New-Object System.Collections.Generic.List[string]; Word = New-Object System.Text.StringBuilder; InWord = $false
           Commands = New-Object System.Collections.Generic.List[object]; Other = New-Object System.Collections.Generic.List[string] }
  $endWord = { if ($st.InWord) { $st.Words.Add($st.Word.ToString()); [void]$st.Word.Clear(); $st.InWord = $false } }
  $endCommand = { & $endWord; if ($st.Words.Count -gt 0) { $st.Commands.Add([string[]]$st.Words.ToArray()); $st.Words.Clear() } }
  # A $ at $i: the characters it consumes, appending a positional parameter's value or noting Other.
  $dollar = {
    param([int]$i, [bool]$quoted)
    $next = if ($i + 1 -lt $Text.Length) { $Text[$i + 1] } else { [char]0 }
    $digit = $null; $used = 1
    if ($next -match '[0-9]') { $digit = [int]"$next"; $used = 2 }
    elseif ($next -eq '{' -and $i + 3 -lt $Text.Length -and $Text[$i + 2] -match '[0-9]' -and $Text[$i + 3] -eq '}') { $digit = [int]"$($Text[$i + 2])"; $used = 4 }
    elseif ($next -eq '{' -and $i + 5 -lt $Text.Length -and $Text[$i + 2] -match '[0-9]' -and $Text.Substring($i + 3, 3) -eq ':?}') {
      # ${N:?}: the value, or, unset or empty, bash prints an error and the script stops there.
      $digit = [int]"$($Text[$i + 2])"; $used = 6
      if ($digit -ge $Positional.Count -or -not $Positional[$digit]) { $st.Other.Add('${' + $digit + ':?} unset or empty: bash stops'); return $used }
    }
    elseif ($next -eq '(') { $st.Other.Add('command substitution $(') ; return 2 }
    elseif ("$next" -match '[A-Za-z_{?@*#$!-]') { $st.Other.Add("expansion `$$next"); return 2 }
    else { [void]$st.Word.Append('$'); $st.InWord = $true; return 1 }
    if (-not $quoted) { $st.Other.Add("unquoted expansion of `$$digit") }
    if ($digit -lt $Positional.Count) { [void]$st.Word.Append($Positional[$digit]) }
    $st.InWord = $true
    return $used
  }
  $i = 0
  while ($i -lt $Text.Length) {
    $c = $Text[$i]
    if ($c -eq ' ' -or $c -eq "`t") { & $endWord; $i++; continue }
    if ($c -eq "`n" -or $c -eq ';' -or $c -eq '&' -or $c -eq '|') { & $endCommand; $i++; continue }
    if ($c -eq '<' -or $c -eq '>') { $st.Other.Add("redirection $c"); & $endWord; $i++; continue }
    if ($c -eq '(' -or $c -eq ')') { $st.Other.Add("subshell $c"); & $endWord; $i++; continue }
    if ($c -eq '#' -and -not $st.InWord) {
      $st.Other.Add('comment')
      while ($i -lt $Text.Length -and $Text[$i] -ne "`n") { $i++ }
      continue
    }
    if ($c -eq [char]96) { $st.Other.Add('command substitution `'); $i++; continue }
    if ($c -eq '\') {
      if ($i + 1 -lt $Text.Length -and $Text[$i + 1] -ne "`n") { [void]$st.Word.Append($Text[$i + 1]); $st.InWord = $true }
      $i += 2; continue
    }
    if ($c -eq [char]39) {
      $close = $Text.IndexOf([char]39, $i + 1)
      if ($close -lt 0) { $st.Other.Add('unterminated single quote'); break }
      [void]$st.Word.Append($Text.Substring($i + 1, $close - $i - 1)); $st.InWord = $true
      $i = $close + 1; continue
    }
    if ($c -eq '"') {
      $st.InWord = $true
      $i++
      $closed = $false
      while ($i -lt $Text.Length) {
        $d = $Text[$i]
        if ($d -eq '"') { $closed = $true; $i++; break }
        if ($d -eq '\' -and $i + 1 -lt $Text.Length -and "$($Text[$i + 1])" -match '[$`"\\\n]') {
          if ($Text[$i + 1] -ne "`n") { [void]$st.Word.Append($Text[$i + 1]) }
          $i += 2; continue
        }
        if ($d -eq '$') { $i += (& $dollar $i $true); continue }
        if ($d -eq [char]96) { $st.Other.Add('command substitution `'); $i++; continue }
        [void]$st.Word.Append($d); $i++
      }
      if (-not $closed) { $st.Other.Add('unterminated double quote'); break }
      continue
    }
    if ($c -eq '$') { $i += (& $dollar $i $false); continue }
    [void]$st.Word.Append($c); $st.InWord = $true; $i++
  }
  & $endCommand
  return [pscustomobject]@{ Commands = $st.Commands.ToArray(); Other = $st.Other.ToArray() }
}

# The test step bash would run from a docker argument list: the script is the element after -lc,
# its positional parameters the elements after the script ($0 first), and the step is the script
# from its ctest line to the end.
function Read-TestStep([string[]]$runArgs) {
  $at = [Array]::IndexOf($runArgs, '-lc')
  $text = $runArgs[$at + 1]
  $m = [regex]::Match($text, '(?m)^(exec )?ctest --preset ')
  if (-not $m.Success) { throw 'the script has no ctest line' }
  $positional = if ($runArgs.Count -gt $at + 2) { [string[]]$runArgs[($at + 2)..($runArgs.Count - 1)] } else { [string[]]@() }
  return ConvertFrom-ShellText -Text $text.Substring($m.Index) -Positional $positional
}
function Test-SameList([object[]]$a, [object[]]$b) {
  if ($a.Count -ne $b.Count) { return $false }
  for ($k = 0; $k -lt $a.Count; $k++) { if (-not ([string]$a[$k] -ceq [string]$b[$k])) { return $false } }
  return $true
}

# A single quote, a double quote, a semicolon, $(, a backtick, a comment and a newline, ending in a
# backslash: every way the old splice let text out of its quotes, and the Windows command line's one
# trap (a backslash before the closing quote).
$q1 = [string][char]39; $q2 = [string][char]34; $bt = [string][char]96
$hostileFilter = '^tools\.(lint|docs)' + $q1 + '; echo ' + $q2 + 'one $(echo two) ' + $bt + 'echo three' + $bt + $q2 + ' #' + "`n" + 'echo four ' + $q1 + '\'
$t299Base = Get-BuildContainerArgs -SrcVolume s -DepsVolume d -RoleLabel l -Role build
function Get-T299RunArgs([string]$filter, [int]$repeat = 0, [switch]$NoTest) {
  Get-PresetRunArgs -ContainerName c -BuildContainerArgs $t299Base -Image img -Name 'linux-clang-minimal' -Test:(-not $NoTest) `
                    -Filter $filter -Repeat $repeat -FetchCacheArgs '-DENGINE_FETCH_CACHE=/fetch'
}

Test-That 'T299: the reader sees the old splice of that filter, as text, run more than ctest' {
  # The line as Get-PresetScript wrote it before 2026-12-05: the "before", never run.
  $old = ConvertFrom-ShellText -Text "ctest --preset linux-clang-minimal -R '$hostileFilter'"
  $old.Commands.Count -gt 1 -and $old.Other.Count -gt 0
}
Test-That 'T299: a filter holding quotes, a semicolon, $(, a backtick and a newline reaches ctest as one argument, and nothing else runs' {
  $step = Read-TestStep (Get-T299RunArgs $hostileFilter 3)
  $step.Other.Count -eq 0 -and $step.Commands.Count -eq 1 -and
    (Test-SameList $step.Commands[0] @('exec', 'ctest', '--preset', 'linux-clang-minimal', '-R', $hostileFilter, '--repeat', 'until-fail:3'))
}
Test-That 'T299: the filter is the list''s last element, after bash as $0, and the only one that differs from a plain filter''s list' {
  $a = Get-T299RunArgs $hostileFilter
  $b = Get-T299RunArgs '^tools\.'
  $a.Count -eq $b.Count -and (Test-SameList $a[0..($a.Count - 2)] $b[0..($b.Count - 2)]) -and $a[-1] -ceq $hostileFilter -and
    $a[-2] -ceq 'bash' -and $a[-3].StartsWith('set -eo pipefail') -and $a[-4] -ceq '-lc' -and $a[-5] -ceq 'bash' -and $a[-6] -ceq 'img' -and
    (Test-SameList $a[0..2] @('run', '--name', 'c')) -and (Test-SameList $a[3..($a.Count - 7)] $t299Base)
}
Test-That 'T299: no filter hands no positional parameter and writes no -R; without -Test there is no ctest and no filter' {
  $none = Get-T299RunArgs ''
  $noTest = Get-T299RunArgs $hostileFilter -NoTest
  $step = Read-TestStep $none
  $none[-2] -ceq '-lc' -and $step.Other.Count -eq 0 -and (Test-SameList $step.Commands[0] @('exec', 'ctest', '--preset', 'linux-clang-minimal')) -and
    $noTest[-2] -ceq '-lc' -and $noTest[-1] -notmatch 'ctest' -and -not ($noTest -ceq $hostileFilter)
}
Test-That 'T299: the test step is the script''s last line and an exec, so the container''s exit status is CTest''s own' {
  $text = (Get-T299RunArgs '^tools\.' 2)[-3]
  $all = @($text -split "`n")
  $all[0] -eq 'set -eo pipefail' -and $all[-1] -ceq 'exec ctest --preset linux-clang-minimal -R "${1:?}" --repeat until-fail:2' -and
    @($all | Where-Object { $_ -match 'ctest --preset' }).Count -eq 1
}
Test-That 'T299: the module refuses a preset name that is not a plain name, a job count under 1 and a negative repeat' {
  $refused = 0
  foreach ($bad in @({ Get-PresetScript -Name 'linux-clang-debug;x' -FetchCacheArgs 'x' }, { Get-PresetScript -Name 'linux clang' -FetchCacheArgs 'x' },
                     { Get-PresetScript -Name "linux-clang-debug`n" -FetchCacheArgs 'x' },
                     { Get-PresetScript -Name 'linux-clang-debug' -Jobs 0 -FetchCacheArgs 'x' }, { Get-PresetScript -Name 'linux-clang-debug' -Repeat -1 -FetchCacheArgs 'x' })) {
    try { & $bad | Out-Null } catch { $refused++ }
  }
  $refused -eq 5
}
Test-That 'T299: a script asked for a filter and run with no $1, or an empty one, stops at the ctest line instead of selecting every test' {
  # Get-PresetScript called alone, or a shell that lost its positional parameters: bash's ${1:?}.
  $alone = Get-PresetRunArgs -ContainerName c -BuildContainerArgs $t299Base -Image img -Name 'linux-clang-minimal' -Test -Filter 'x' -FetchCacheArgs 'x'
  $lost = [string[]]$alone[0..($alone.Count - 3)]
  $empty = [string[]](@($lost) + @('bash', ''))
  $a = Read-TestStep $lost
  $b = Read-TestStep $empty
  @($a.Other | Where-Object { $_ -match 'unset or empty' }).Count -eq 1 -and @($b.Other | Where-Object { $_ -match 'unset or empty' }).Count -eq 1
}
Test-That 'T299: linux-build.ps1 pins how PowerShell hands docker its arguments and keeps a native status in $LASTEXITCODE' {
  $text = [IO.File]::ReadAllText($buildScript)
  $text -cmatch '(?m)^\$PSNativeCommandArgumentPassing = ''Standard''\r?$' -and $text -cmatch '(?m)^\$PSNativeCommandUseErrorActionPreference = \$false\r?$'
}
Test-That 'T299: the presets -Preset accepts are CMakePresets.json''s visible linux- configure presets' {
  $names = Get-LinuxPresetNames -PresetsJson ([IO.File]::ReadAllText((Join-Path $PSScriptRoot '../CMakePresets.json')))
  $sample = Get-LinuxPresetNames -PresetsJson '{"configurePresets":[{"name":"base","hidden":true},{"name":"linux-hidden","hidden":true},{"name":"linux-a"},{"name":"msvc-debug"}]}'
  ($names -ccontains 'linux-clang-debug') -and ($names -ccontains 'linux-server') -and -not ($names -ccontains 'msvc-debug') -and
    @($names | Where-Object { $_ -notmatch '^linux-[a-z0-9-]+$' }).Count -eq 0 -and (Test-SameList $sample @('linux-a'))
}
# The one passage the list itself cannot show: PowerShell writing a Windows command line for a native
# program, which parses it back by the C runtime's rules as docker's does. A child pwsh stands in for
# docker and prints, base64, the last argument its runtime parsed. Quotes, backslashes, a backslash
# before the end and a newline, and nothing a shell would run.
$argvDir = Join-Path ([IO.Path]::GetTempPath()) "engine-linux-argv-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $argvDir | Out-Null
$argvEcho = Join-Path $argvDir 'last-argument.ps1'
Set-Content -LiteralPath $argvEcho -Encoding ascii -Value '[Console]::Out.Write([Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes(([Environment]::GetCommandLineArgs())[-1])))'
Test-That 'T299: handed to a native program as linux-build.ps1 hands docker its arguments, quotes, backslashes and a newline arrive as one argument' {
  $PSNativeCommandArgumentPassing = 'Standard'
  $sent = 'a' + $q2 + 'b c' + $q1 + 'd\' + $q2 + 'e\\ f' + "`n" + 'g h\'
  $back = & pwsh -NoProfile -File $argvEcho $sent  # test-child: direct, since how `&` writes the line is what the case is about
  $LASTEXITCODE -eq 0 -and [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String("$back".Trim())) -ceq $sent
}
Remove-Item -Recurse -Force $argvDir -ErrorAction SilentlyContinue

# --- one doctest case alone (roadmap T524; docs/ci/one-case.md) ---------------------------------------
#
# The name goes into the container's environment as one element of docker's list, so the script and
# every shell in between hold none of it; and the test step, which is an `exec` without a case, ends
# with what CTest's log says of one. The list and the script as text here; the script's end is run by
# bash below, beside the sync's, and the log's reading is tools/build-tree.Tests.ps1's.

$hostileCase = 'FlatMap: ' + $q1 + '; echo ' + $q2 + 'one $(echo two) ' + $bt + 'echo three' + $bt + $q2 + ' # ? * \'
function Get-T524RunArgs([string]$filter, [string]$case, [int]$repeat = 0, [switch]$NoTest) {
  Get-PresetRunArgs -ContainerName c -BuildContainerArgs $t299Base -Image img -Name 'linux-clang-asan' -Test:(-not $NoTest) `
                    -Filter $filter -Case $case -Repeat $repeat -FetchCacheArgs '-DENGINE_FETCH_CACHE=/fetch'
}
# The script's lines after the build's: the test step.
function Get-TestStepLines([string[]]$runArgs) {
  $all = @($runArgs[[Array]::IndexOf($runArgs, '-lc') + 1] -split "`n")
  $at = [Array]::IndexOf($all, 'if [ "$build_status" -ne 0 ]; then exit "$build_status"; fi')
  if ($at -lt 0) { throw 'the script has no line that ends a failed build' }
  return , [string[]]@($all | Select-Object -Skip ($at + 1))
}
Test-That 'T524: the case is one element of docker''s list, after -e and before the image, and the only one that differs from a plain case''s list' {
  $a = Get-T524RunArgs '^containers$' $hostileCase
  $b = Get-T524RunArgs '^containers$' 'FlatMap'
  $at = [Array]::IndexOf($a, 'img')
  $differ = @(0..($a.Count - 1) | Where-Object { -not ($a[$_] -ceq $b[$_]) })
  $a.Count -eq $b.Count -and $a[$at - 2] -ceq '-e' -and $a[$at - 1] -ceq "ENGINE_TEST_CASE=$hostileCase" -and
    $differ.Count -eq 1 -and $differ[0] -eq $at - 1 -and $a[-1] -ceq '^containers$'
}
Test-That 'T524: the test step: the tests that run cases, the log read after them, CTest''s status before the verdict''s' {
  $log = '/src/build/linux-clang-asan/Testing/Temporary/LastTest.log'
  Test-SameList (Get-TestStepLines (Get-T524RunArgs '^containers$' 'FlatMap' 3)) @(
    ': "${ENGINE_TEST_CASE:?}"', "rm -f $log", 'test_status=0',
    'ctest --preset linux-clang-asan -R "${1:?}" --repeat until-fail:3 -L ''^unit$'' -LE ''^(frame_loop|generators)$'' || test_status=$?',
    'case_status=0', "pwsh -NoProfile -File /src/tools/ci/test-case-verdict.ps1 -Log $log || case_status=`$?",
    'if [ "$test_status" -eq 0 ]; then test_status=$case_status; fi', 'exec sh -c ''exit "$1"'' sh "$test_status"')
}
Test-That 'T524: the script the container is told to run is a file of this tree, and it reads the variable the tests read' {
  $header = [IO.File]::ReadAllText((Join-Path $PSScriptRoot '../tests/support/test_environment.h'))
  (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'ci/test-case-verdict.ps1')) -and $header.Contains('k_test_case_env = "ENGINE_TEST_CASE";')
}
Test-That 'T524: with no case the list is what it was, and a case without -Test hands nothing' {
  $none = Get-T524RunArgs '^containers$' ''
  $noTest = Get-T524RunArgs '^containers$' 'FlatMap' -NoTest
  (Test-SameList (Get-TestStepLines $none) @('exec ctest --preset linux-clang-asan -R "${1:?}"')) -and
    @($none -match 'ENGINE_TEST_CASE').Count -eq 0 -and @($noTest -match 'ENGINE_TEST_CASE').Count -eq 0
}
# The verdict's own exits, over a log in CTest's form.
$verdictDir = Join-Path ([IO.Path]::GetTempPath()) "engine-linux-case-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $verdictDir | Out-Null
$verdictLog = Join-Path $verdictDir 'LastTest.log'
function Invoke-CaseVerdict([string]$case, [string[]]$output) {
  [IO.File]::WriteAllLines($verdictLog, [string[]](@('1/1 Testing: containers', '1/1 Test: containers', 'Output:') + $output))
  $saved = [Environment]::GetEnvironmentVariable('ENGINE_TEST_CASE')
  [Environment]::SetEnvironmentVariable('ENGINE_TEST_CASE', $case)
  try { return Invoke-TestScript (Join-Path $PSScriptRoot 'ci/test-case-verdict.ps1') -Log $verdictLog }
  finally { [Environment]::SetEnvironmentVariable('ENGINE_TEST_CASE', $saved) }
}
Test-That 'T524: the verdict exits 0 when a case ran, 1 when none did and 1 when none was asked for' {
  $ran = Invoke-CaseVerdict 'FlatMap*' @('engine-test: case 1 begins: FlatMap: empty map behaves')
  $none = Invoke-CaseVerdict 'FlatMap*' @('[doctest] Status: SUCCESS!')
  $unset = Invoke-CaseVerdict '' @('engine-test: case 1 begins: x')
  $ran.Code -eq 0 -and $ran.Out.Contains("'FlatMap*' ran 1 case(s) in 1 of 1 test(s) started") -and
    $none.Code -eq 1 -and $none.Out -match 'ran no case in the 1 test\(s\) started' -and $unset.Code -eq 1 -and $unset.Out -match 'is not set'
}
Remove-Item -Recurse -Force $verdictDir -ErrorAction SilentlyContinue

# --- the source sync: a file that vanished mid-sync is a warning (rsync's exit 24) ----------------

$syncScript = Get-SyncScript -ExcludeArgs '--exclude=build --exclude=ddc'
Test-That 'the sync runs both rsync stages through the wrapper that remembers an exit 24' {
  $stages = @([regex]::Matches($syncScript, '(?m)^rsync_sync ')).Count
  $bare = @([regex]::Matches($syncScript, '(?m)^rsync ')).Count
  $stages -eq 2 -and $bare -eq 0 -and $syncScript -match '(?m)^rsync_sync\(\) \{' -and
    $syncScript -match '--exclude=build --exclude=ddc /host/ /deps/\.host-mirror/' -and $syncScript -notmatch '@EXCLUDES@|@VANISHED@'
}
Test-That 'the sync script ends with exit 24 and a warning only when a stage saw 24, after both stages and the summary' {
  $lines = $syncScript -split "`n"
  $last = $lines[-1]
  $summary = [Array]::FindIndex($lines, [Predicate[string]]{ param($l) $l -like 'echo "sync: $files files*' })
  $last -match 'rsync_vanished" -ne 0 \]; then echo "sync: warning: rsync exit 24' -and $last -match 'exit 24; fi$' -and
    $summary -gt 0 -and $summary -lt $lines.Count - 1
}
Test-That 'the container''s status: 0 is ok, 24 is a warning, every other code fails' {
  (Resolve-SyncStatus -Status 0) -eq 'ok' -and (Resolve-SyncStatus -Status 24) -eq 'vanished' -and
    (@(1, 2, 12, 23, 25, 30, 125, 137, 255, -1) | Where-Object { (Resolve-SyncStatus -Status $_) -ne 'failed' }).Count -eq 0
}
# The wrapper itself, run by bash over a stub rsync that exits with the code it is given: a 24 lets
# the next stage run and is remembered, a 23 ends the script with 23 before the next line. Where no
# bash is installed (WSL's launcher is not one: it would start a distribution) the case says so and
# does not pass.
$bash = @(Get-Command bash -All -CommandType Application -ErrorAction SilentlyContinue |
  Where-Object { $_.Source -notmatch '\\(System32|WindowsApps)\\' } | Select-Object -ExpandProperty Source)[0]
if (-not $bash -and $IsWindows) {
  $gitBash = Join-Path (Split-Path (Split-Path (Get-Command git -ErrorAction SilentlyContinue).Source)) 'bin/bash.exe'
  if (Test-Path -LiteralPath $gitBash) { $bash = $gitBash }
}
function Invoke-RsyncStub([string]$body) {
  $text = "set -eo pipefail`n" + (Get-RsyncVanishedScript) + "`nrsync() { return `"`$1`"; }`n" + $body + "`n"
  $out = $text.Replace("`r", '') | & $bash -s 2>&1
  [pscustomobject]@{ Code = $LASTEXITCODE; Out = (@($out) -join "`n") }
}
Test-That 'run by bash: a stage that exits 24 is remembered and the next stage runs' {
  if (-not $bash) { throw 'no bash to run the wrapper (Git for Windows'' bash, or /bin/bash)' }
  $r = Invoke-RsyncStub "rsync_sync 24 a`nrsync_sync 0 b`necho `"after: `$rsync_vanished`""
  $r.Code -eq 0 -and $r.Out -eq 'after: 1'
}
Test-That 'run by bash: any other code ends the script at once with that code' {
  if (-not $bash) { throw 'no bash to run the wrapper (Git for Windows'' bash, or /bin/bash)' }
  $r23 = Invoke-RsyncStub "rsync_sync 23 a`necho reached"
  $r0 = Invoke-RsyncStub "rsync_sync 0 a`necho `"clean: `$rsync_vanished`""
  $r23.Code -eq 23 -and $r23.Out -notmatch 'reached' -and $r0.Code -eq 0 -and $r0.Out -eq 'clean: 0'
}
# T524's test step, run by the same bash with functions in the place of its programs: `ctest` and `pwsh`
# exit as told, and `ctest` says what filter it was given.
function Invoke-CaseStep([int]$ctest, [int]$verdict, [string]$case = 'FlatMap', [switch]$Login) {
  $step = (Get-TestStepLines (Get-T524RunArgs '^containers$' 'FlatMap')) -join "`n"
  $text = "set -eo pipefail`nrm() { :; }`nctest() { echo `"asked `$4`"; return $ctest; }`npwsh() { echo read; return $verdict; }`n" +
    "ENGINE_TEST_CASE='$case'`nset -- '^containers`$'`n$step`n"
  [string[]]$shell = if ($Login) { '-l', '-s' } else { '-s' }
  $out = $text | & $bash @shell 2>&1
  [pscustomobject]@{ Code = $LASTEXITCODE; Out = (@($out) -join '|') }
}
Test-That 'T524: run by bash: CTest''s failure is the status, the verdict''s where CTest passed, and the log is read after both' {
  if (-not $bash) { throw 'no bash to run the step (Git for Windows'' bash, or /bin/bash)' }
  $green = Invoke-CaseStep 0 0
  $red = Invoke-CaseStep 8 0
  $both = Invoke-CaseStep 8 1
  $none = Invoke-CaseStep 0 1
  $green.Code -eq 0 -and $green.Out -eq 'asked ^containers$|read' -and $red.Code -eq 8 -and $red.Out -eq $green.Out -and
    $both.Code -eq 8 -and $none.Code -eq 1
}
# The container's bash is a login shell (`-lc`), and one that leaves by `exit` runs its user's
# ~/.bash_logout first: Ubuntu's own fails where there is no console, and under `set -e` that failure
# was the status of a run that had passed. The home here holds one that always fails.
Test-That 'T524: run by a login bash whose ~/.bash_logout fails: the status is still the run''s' {
  if (-not $bash) { throw 'no bash to run the step (Git for Windows'' bash, or /bin/bash)' }
  $loginHome = Join-Path ([IO.Path]::GetTempPath()) "engine-linux-login-$([guid]::NewGuid().ToString('N'))"
  New-Item -ItemType Directory -Force -Path $loginHome | Out-Null
  [IO.File]::WriteAllText((Join-Path $loginHome '.bash_logout'), "echo logout`nfalse`n")
  $savedHome = [Environment]::GetEnvironmentVariable('HOME')
  try {
    [Environment]::SetEnvironmentVariable('HOME', $loginHome)
    # The stand-in works: a login shell that says `exit 0` under set -e ends with the logout's failure.
    $null = "set -e`nexit 0`n" | & $bash -l -s 2>&1
    $bare = $LASTEXITCODE
    $codes = @(foreach ($c in @(@(0, 0), @(8, 0), @(0, 1))) { (Invoke-CaseStep $c[0] $c[1] -Login).Code })
  } finally {
    # A null given to a .NET string parameter arrives as '', which from .NET 9 on sets an empty variable.
    if ($null -eq $savedHome) { Remove-Item -LiteralPath 'Env:HOME' -ErrorAction SilentlyContinue }
    else { [Environment]::SetEnvironmentVariable('HOME', $savedHome) }
    Remove-Item -Recurse -Force $loginHome -ErrorAction SilentlyContinue
  }
  $bare -eq 1 -and ($codes -join ' ') -eq '0 8 1' -and
    [Environment]::GetEnvironmentVariable('HOME') -ceq $savedHome # as found: unset ($null) is not empty
}
Test-That 'T524: run by bash: with the variable empty the step stops before ctest' {
  if (-not $bash) { throw 'no bash to run the step (Git for Windows'' bash, or /bin/bash)' }
  $r = Invoke-CaseStep 0 0 ''
  $r.Code -ne 0 -and $r.Out -notmatch 'asked' -and $r.Out -match 'ENGINE_TEST_CASE'
}

# --- the compiler cache: the Windows half (tools/lib/CompilerCache.psm1, `tools/dev.ps1 configure`) -----
#
# Tested here rather than in a test of its own because tools.linux_build is the CTest test the
# compiler cache already has, and registering another is a cmake/ change for a pure function.

Import-Module (Join-Path $PSScriptRoot 'lib/CompilerCache.psm1') -Force
$mainRoot = 'D:\work\engine'
$common = 'D:/work/engine/.git'
Test-That 'the main checkout is primary, an agent''s and the gate''s worktrees are theirs, any other is a worktree' {
  (Get-CheckoutKind -Root $mainRoot -GitDir 'D:/work/engine/.git' -CommonDir $common -Branch 'main') -eq 'primary' -and
    (Get-CheckoutKind -Root 'D:\work\engine' -GitDir 'd:\work\engine\.git\' -CommonDir $common) -eq 'primary' -and
    (Get-CheckoutKind -Root 'D:\work\engine\.claude\worktrees\agent-a1' -GitDir "$common/worktrees/agent-a1" -CommonDir $common -Branch 'worktree-agent-a1') -eq 'agent' -and
    (Get-CheckoutKind -Root 'D:\work\ge-gate' -GitDir "$common/worktrees/ge-gate" -CommonDir $common -Branch 'gate') -eq 'gate' -and
    (Get-CheckoutKind -Root 'D:\work\mine' -GitDir "$common/worktrees/mine" -CommonDir $common -Branch 'gate-notes') -eq 'worktree'
}
Test-That 'ccache''s version line parses, and anything else is $null' {
  (ConvertFrom-CcacheVersion 'ccache version 4.13.1') -eq [version]'4.13.1' -and (ConvertFrom-CcacheVersion 'ccache version 4.9') -eq [version]'4.9' -and
    $null -eq (ConvertFrom-CcacheVersion 'command not found')
}
$exe = 'C:\Users\someone\AppData\Local\Microsoft\WinGet\Links\ccache.exe'
$linksOnly = { param($p) $p -eq $exe }
$nowhere = { param($p) $false }
Test-That 'ccache on PATH is the one used, wherever else one is' {
  $f = Find-Ccache -OnPath 'C:\tools\ccache.exe' -LocalAppData 'C:\Users\someone\AppData\Local' -Exists $linksOnly
  $f.Path -eq 'C:\tools\ccache.exe' -and $f.Where -eq 'PATH'
}
Test-That 'a shell started before winget installed it finds the one in WinGet''s Links, and says so' {
  $f = Find-Ccache -OnPath '' -LocalAppData 'C:\Users\someone\AppData\Local\' -Exists $linksOnly
  $f.Path -eq $exe -and $f.Where -eq 'WinGet Links'
}
Test-That 'neither on PATH nor in Links, or no LOCALAPPDATA: none, and the plan says how to install it' {
  $null -eq (Find-Ccache -OnPath '' -LocalAppData 'C:\Users\someone\AppData\Local' -Exists $nowhere) -and
    $null -eq (Find-Ccache -OnPath '' -LocalAppData '' -Exists $linksOnly)
}
function Plan([string]$kind, [string]$setting = '', [string]$e = $exe, [version]$v = [version]'4.13.1', [string]$dir = '', [bool]$win = $true) {
  Get-CcachePlan -Kind $kind -Setting $setting -Exe $e -Version $v -MainRoot $mainRoot -CacheDir $dir -IsWindows $win
}
Test-That 'on by default in an agent''s worktree and the gate''s' { (Plan agent).Enabled -and (Plan gate).Enabled }
Test-That 'off in the primary checkout and any other worktree, and says how to turn it on and why it is off' {
  $p = Plan primary
  -not $p.Enabled -and $p.Reason -match 'ENGINE_CCACHE=1' -and $p.Reason -match 'debug information' -and -not (Plan worktree).Enabled
}
Test-That 'ENGINE_CCACHE=1 turns it on there, and ENGINE_CCACHE=0 off everywhere' {
  (Plan primary '1').Enabled -and (Plan worktree '1').Enabled -and -not (Plan agent '0').Enabled -and -not (Plan gate '0').Enabled
}
Test-That 'no ccache on PATH, one older than 4.13, or not Windows: off, and the build is what it was' {
  -not (Plan agent '' '').Enabled -and (Plan agent '' '').Reason -match 'winget install ccache' -and
    -not (Plan agent '' $exe ([version]'4.12.2')).Enabled -and -not (Plan agent '' $exe $null).Enabled -and
    -not (Plan agent '' $exe ([version]'4.13') '' $false).Enabled -and
    (@(Get-CcacheConfigureArgs -Plan (Plan agent '' '') -CachedLauncher '')).Count -eq 0
}
$on = Plan agent
Test-That 'base_dir is the main checkout''s parent, which holds every worktree and the gate''s; the cache is beside it' {
  $on.BaseDir -eq 'D:\work' -and $on.CacheDir -eq 'D:\work\engine_local\ccache' -and
    (Plan agent '' $exe ([version]'4.13') 'E:\cc').CacheDir -eq 'E:\cc'
}
Test-That 'the launcher carries every setting, so a build from an IDE or straight through ninja caches the same way' {
  $on.Launcher -eq 'C:/Users/someone/AppData/Local/Microsoft/WinGet/Links/ccache.exe;base_dir=D:/work;cache_dir=D:/work/engine_local/ccache;hash_dir=false;max_size=30G'
}
Test-That 'configured on: both launchers, debug information in the object for the configurations that carry it, no precompiled headers' {
  $a = @(Get-CcacheConfigureArgs -Plan $on -CachedLauncher '')
  $a.Count -eq 4 -and $a[3] -eq '-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON' -and $a[0] -eq "-DCMAKE_C_COMPILER_LAUNCHER=$($on.Launcher)" -and $a[1] -eq "-DCMAKE_CXX_COMPILER_LAUNCHER=$($on.Launcher)" -and
    $a[2] -eq '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>'
}
Test-That 'switched off over a tree it was on in: the four variables removed; over any other tree: nothing' {
  $off = Plan primary
  $a = @(Get-CcacheConfigureArgs -Plan $off -CachedLauncher $on.Launcher)
  ($a -join ' ') -eq '-UCMAKE_C_COMPILER_LAUNCHER -UCMAKE_CXX_COMPILER_LAUNCHER -UCMAKE_MSVC_DEBUG_INFORMATION_FORMAT -UCMAKE_DISABLE_PRECOMPILE_HEADERS' -and
    (@(Get-CcacheConfigureArgs -Plan $off -CachedLauncher '')).Count -eq 0 -and
    (@(Get-CcacheConfigureArgs -Plan $off -CachedLauncher 'sccache')).Count -eq 0
}
Test-That 'a tree reconfigures when its launcher is not the one wanted, and only then' {
  (Test-CcacheReconfigure -Plan $on -CachedLauncher '') -and -not (Test-CcacheReconfigure -Plan $on -CachedLauncher $on.Launcher) -and
    (Test-CcacheReconfigure -Plan (Plan primary) -CachedLauncher $on.Launcher) -and -not (Test-CcacheReconfigure -Plan (Plan primary) -CachedLauncher '') -and
    (Test-CcacheReconfigure -Plan (Plan agent '' $exe ([version]'4.13') 'E:\cc') -CachedLauncher $on.Launcher)
}

# --- what the cache answered in one build (tools/lib/CompilerCache.psm1, Format-CcacheReport; roadmap T401) ---
#
# Over `ccache --print-stats` as it prints: a counter, a tab, a value. dev.ps1's own use of it, with
# the cache on and off, is tools/build-tree.Tests.ps1's. `--print-log-stats` gives the cache's two
# limits beside the counts, whatever the log holds, so a build's own counts here carry them.

function Stats([string[]]$pairs) { ConvertFrom-CcacheStatistics @($pairs | ForEach-Object { $_ -replace ' ', "`t" }) }
Test-That 'ccache''s counters parse, and a text that holds none is not a row of zeros' {
  $c = Stats @('cache_miss 12', 'direct_cache_hit 1584', 'stats_updated_timestamp 1766400000')
  $c.Count -eq 3 -and $c['cache_miss'] -eq 12 -and $c['direct_cache_hit'] -eq 1584 -and
    $null -eq (ConvertFrom-CcacheStatistics @('No stats log has been configured')) -and $null -eq (ConvertFrom-CcacheStatistics @())
}
$statsBefore = Stats @('cache_miss 100', 'direct_cache_hit 900', 'preprocessed_cache_hit 50', 'files_in_cache 7000')
$statsAfter = Stats @('cache_miss 140', 'direct_cache_hit 1000', 'preprocessed_cache_hit 60', 'files_in_cache 7100', 'local_storage_hit 220', 'called_for_link 4')
Test-That 'one line a build: its own counts in the containers'' words, then the machine''s before and after' {
  $own = Stats @('cache_miss 1', 'direct_cache_hit 1584', 'preprocessed_cache_hit 0', 'direct_cache_miss 1', 'local_storage_write 2', 'could_not_use_precompiled_header 3',
                 'max_cache_size_kibibyte 5242880', 'max_files_in_cache 1000')
  (Format-CcacheReport -Own $own -Before $statsBefore -After $statsAfter) -ceq
    'ccache: 1584 of 1585 compiles from the cache (99.9%: 1584 direct, 0 preprocessed), 1 compiled, 3 not cacheable; the machine''s counters 950 hits, 100 misses before and 1060, 140 after'
}
Test-That 'a build that compiled nothing says so, and an uncacheable compile alone is not nothing' {
  (Format-CcacheReport -Own (Stats @('cache_miss 0', 'max_cache_size_kibibyte 5242880')) -Before $statsBefore -After $statsBefore).StartsWith('ccache: nothing was compiled; the machine''s counters 950 hits, ') -and
    (Format-CcacheReport -Own (Stats @('called_for_link 2')) -Before $null -After $null) -ceq
      'ccache: 0 of 0 compiles from the cache (0.0%: 0 direct, 0 preprocessed), 0 compiled, 2 not cacheable; the machine''s counters were not read'
}
Test-That 'its own counts not read: said, and the machine''s difference is named as every checkout''s' {
  (Format-CcacheReport -Own $null -Before $statsBefore -After $statsAfter) -ceq
    ('ccache: this build''s own counts were not read; the machine''s counters 950 hits, 100 misses before and 1060, 140 after; ' +
     'every checkout''s compiles between those: 110 of 150 compiles from the cache (73.3%: 100 direct, 10 preprocessed), 40 compiled, 4 not cacheable')
}

# --- the shader compile cache's switch (tools/lib/CompilerCache.psm1, Get-ShaderCachePlan; roadmap T76) -----

function ShaderPlan([string]$kind, [string]$setting = '', [string]$dir = '') {
  Get-ShaderCachePlan -Kind $kind -Setting $setting -MainRoot $mainRoot -CacheDir $dir
}
Test-That 'the shader cache is on in an agent''s worktree and the gate''s, off in the primary checkout and any other worktree' {
  (ShaderPlan agent).Enabled -and (ShaderPlan gate).Enabled -and -not (ShaderPlan primary).Enabled -and
    -not (ShaderPlan worktree).Enabled -and (ShaderPlan primary).Reason -match 'ENGINE_SHADER_CACHE=1'
}
Test-That 'ENGINE_SHADER_CACHE=1 turns it on there, ENGINE_SHADER_CACHE=0 off everywhere, and ccache''s switch is not its' {
  (ShaderPlan primary '1').Enabled -and (ShaderPlan worktree '1').Enabled -and -not (ShaderPlan agent '0').Enabled -and
    -not (ShaderPlan gate '0').Enabled -and (ShaderPlan agent '0').Reason -eq 'ENGINE_SHADER_CACHE=0'
}
Test-That 'its store is beside ccache''s, forward slashes for CMake, or ENGINE_SHADER_CACHE_DIR' {
  (ShaderPlan agent).Dir -eq 'D:/work/engine_local/shader-cache' -and (ShaderPlan gate '' 'E:\sc').Dir -eq 'E:/sc'
}
Test-That 'configured on: the store; off over a tree that named one: an empty store; otherwise nothing' {
  $a = @(Get-ShaderCacheConfigureArgs -Plan (ShaderPlan agent) -CachedDir '')
  $b = @(Get-ShaderCacheConfigureArgs -Plan (ShaderPlan primary) -CachedDir 'D:/work/engine_local/shader-cache')
  $c = @(Get-ShaderCacheConfigureArgs -Plan (ShaderPlan primary) -CachedDir '')
  $a.Count -eq 1 -and $a[0] -eq '-DENGINE_SHADER_CACHE_DIR=D:/work/engine_local/shader-cache' -and
    $b.Count -eq 1 -and $b[0] -eq '-DENGINE_SHADER_CACHE_DIR=' -and $c.Count -eq 0
}
Test-That 'a tree reconfigures when its store is not the one wanted, and only then' {
  $on = ShaderPlan agent
  (Test-ShaderCacheReconfigure -Plan $on -CachedDir '') -and -not (Test-ShaderCacheReconfigure -Plan $on -CachedDir $on.Dir) -and
    (Test-ShaderCacheReconfigure -Plan (ShaderPlan primary) -CachedDir $on.Dir) -and -not (Test-ShaderCacheReconfigure -Plan (ShaderPlan primary) -CachedDir '') -and
    (Test-ShaderCacheReconfigure -Plan (ShaderPlan agent '' 'E:\sc') -CachedDir $on.Dir)
}

# --- a corrupt object at the link: what `tools/dev.ps1 build` removes and rebuilds (LNK1236) -------------
#
# The lines as the gate's msvc-release build printed them on 2026-11-14 (shortened), and ninja's query
# of the library as `ninja -t query` prints it.

$gateLog = @(
  '[429/946] Linking CXX executable domain\doc\engine_doc_tests.exe',
  'FAILED: [code=4294967295] domain/doc/engine_doc_tests.exe ',
  'LINK Pass 1: command "C:\PROGRA~1\link.exe /nologo domain\doc\CMakeFiles\engine_doc_tests.dir\tests\document_tests.cpp.obj /out:domain\doc\engine_doc_tests.exe domain\doc\engine_doc.lib  engine_test_main.lib  /WHOLEARCHIVE:schemas\engine_schemas_impl.lib  foundation\io\engine_io.lib" failed (exit code 1236) with the following output:',
  'engine_schemas_impl.lib(protocol.cpp.obj) : fatal error LNK1236: corrupt or invalid COFF sections',
  '',
  '[430/946] Linking CXX executable domain\geometry\engine_geometry_bench.exe',
  'FAILED: [code=4294967295] apps/x/x_tests.exe ',
  'engine_schemas_impl.lib(protocol.cpp.obj) : fatal error LNK1236: corrupt or invalid COFF sections',
  'systems\scene_collision\CMakeFiles\engine_scene_collision_impl.dir\src\collision_draw.cpp.obj : fatal error LNK1236: corrupt or invalid COFF sections',
  'ninja: build stopped: subcommand failed.')
$libQuery = @(
  'schemas/engine_schemas_impl.lib:',
  '  input: CXX_STATIC_LIBRARY_LINKER__engine_schemas_impl_Release',
  '    schemas/CMakeFiles/engine_schemas_impl.dir/generated/schemas/src/doc.cpp.obj',
  '    schemas/CMakeFiles/engine_schemas_impl.dir/generated/schemas/src/protocol.cpp.obj',
  '    schemas/CMakeFiles/engine_schemas_impl.dir/generated/schemas/src/tissue.cpp.obj',
  '    || cmake_object_order_depends_target_engine_schemas_impl',
  '  outputs:',
  '    domain/doc/engine_doc_tests.exe',
  '    protocol.cpp.obj')
$aliasQuery = @('engine_schemas_impl.lib:', '  input: phony', '    schemas/engine_schemas_impl.lib', '  outputs:', '    all')
$asked = New-Object System.Collections.Generic.List[string]
$fakeNinja = { param($t) $asked.Add($t); if ($t -match '[\\/]') { $libQuery } else { $aliasQuery } }

Test-That 'LNK1236 lines are found, once per object: an archive member and an object linked directly' {
  $e = Find-CorruptObjectError $gateLog
  $e.Count -eq 2 -and $e[0].Library -eq 'engine_schemas_impl.lib' -and $e[0].Member -eq 'protocol.cpp.obj' -and $null -eq $e[0].Object -and
    $e[1].Object -eq 'systems\scene_collision\CMakeFiles\engine_scene_collision_impl.dir\src\collision_draw.cpp.obj' -and $null -eq $e[1].Library
}
Test-That 'a build that failed for another reason has none, and is not retried' {
  (Find-CorruptObjectError @('x.cpp(3): error C2065: ''y'': undeclared identifier', 'LINK : fatal error LNK1104: cannot open file ''a.exe''')).Count -eq 0 -and
    (Get-CorruptObjectRepair -Lines @('ninja: build stopped: subcommand failed.') -Query $fakeNinja).Count -eq 0
}
Test-That 'ninja''s query gives the explicit inputs, without the order-only ones or the outputs' {
  $i = ConvertFrom-NinjaQueryInput $libQuery
  $i.Count -eq 3 -and $i[1] -eq 'schemas/CMakeFiles/engine_schemas_impl.dir/generated/schemas/src/protocol.cpp.obj'
}
Test-That 'the library named by file alone is found on the failed link''s command line, /WHOLEARCHIVE: and all' {
  (Resolve-LinkedLibrary $gateLog 'engine_schemas_impl.lib' $null) -eq 'schemas\engine_schemas_impl.lib'
}
Test-That 'or through the phony alias CMake writes for it when no command line names it' {
  (Resolve-LinkedLibrary @('engine_schemas_impl.lib(protocol.cpp.obj) : fatal error LNK1236: x') 'engine_schemas_impl.lib' $fakeNinja) -eq 'schemas/engine_schemas_impl.lib'
}
$asked.Clear()
$repairs = Get-CorruptObjectRepair -Lines $gateLog -Query $fakeNinja
Test-That 'the repair removes that one object and its library, and rebuilds the library' {
  $r = $repairs[0]
  $repairs.Count -eq 2 -and $r.Library -eq 'schemas\engine_schemas_impl.lib' -and $r.Target -eq 'schemas\engine_schemas_impl.lib' -and
    ($r.Remove -join '|') -eq 'schemas/CMakeFiles/engine_schemas_impl.dir/generated/schemas/src/protocol.cpp.obj|schemas\engine_schemas_impl.lib' -and
    ($asked -join '|') -eq 'schemas\engine_schemas_impl.lib'
}
Test-That 'and an object linked directly is removed and rebuilt itself' {
  $r = $repairs[1]
  $r.Target -eq $r.Objects[0] -and ($r.Remove -join '|') -eq $r.Objects[0] -and $r.Objects[0] -match 'collision_draw\.cpp\.obj$'
}
Test-That 'a member the build graph does not show is named and not repaired' {
  $r = @(Get-CorruptObjectRepair -Lines @('engine_x.lib(gone.cpp.obj) : fatal error LNK1236: corrupt or invalid COFF sections') -Query { param($t) @() })
  $r.Count -eq 1 -and $r[0].Remove.Count -eq 0 -and $r[0].Named -eq 'engine_x.lib(gone.cpp.obj)'
}
Test-That 'LNK1107 on a library (a short archive, 2026-11-14) re-archives that library alone' {
  $r = @(Get-CorruptObjectRepair -Lines @(
      'domain\flora\engine_flora.lib : fatal error LNK1107: invalid or corrupt file: cannot read at 0x8000009E',
      'LINK : fatal error LNK1107: ignored, it names no file') -Query $fakeNinja)
  $r.Count -eq 1 -and $r[0].Code -eq 'LNK1107' -and $r[0].Target -eq 'domain\flora\engine_flora.lib' -and
    ($r[0].Remove -join '|') -eq 'domain\flora\engine_flora.lib' -and $r[0].Objects.Count -eq 0
}
Test-That 'and on an object, that object' {
  $r = @(Get-CorruptObjectRepair -Lines @('apps\x\CMakeFiles\x.dir\main.cpp.obj : fatal error LNK1107: invalid or corrupt file: cannot read at 0x10') -Query $fakeNinja)
  $r.Count -eq 1 -and $r[0].Code -eq 'LNK1107' -and $r[0].Target -eq 'apps\x\CMakeFiles\x.dir\main.cpp.obj'
}
Test-That 'tools/dev.ps1 build retries once, with CCACHE_RECACHE=1 for the rebuild only, and fails as before otherwise' {
  $dev = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'dev.ps1')
  $dev -match "'--parallel', `"\`$jobs`"" -and $dev -match 'FreeVirtualMemory' -and
  $dev -match 'Get-CorruptObjectRepair -Lines \$built\.Lines' -and $dev -match "\`$env:CCACHE_RECACHE = '1'" -and
    $dev -match 'finally \{ \$env:CCACHE_RECACHE = \$recache \}' -and
    ([regex]::Matches($dev, 'throw "build failed')).Count -ge 4
}

# The image being linked refused (LNK1136, T473). The lines are a release build's of 2026-12-24,
# shortened. The builds are written down and the files are a few letters of text.
$imageLog = @(
  '[1757/1893] Linking CXX executable foundation\io\engine_io_bench.exe',
  '[1758/1893] Linking CXX executable foundation\content_class\engine_content_class_bench.exe',
  'FAILED: [code=4294967295] foundation/content_class/engine_content_class_bench.exe ',
  'LINK Pass 1: command "link.exe /nologo /out:foundation\content_class\engine_content_class_bench.exe /debug /INCREMENTAL /WHOLEARCHIVE:schemas\engine_schemas_impl.lib" failed (exit code 1136) with the following output:',
  'foundation\content_class\engine_content_class_bench.exe : fatal error LNK1136: invalid or corrupt file',
  '',
  '[1759/1893] Linking CXX executable foundation\io\engine_io_tests.exe',
  'ninja: build stopped: subcommand failed.')
$benchImage = 'foundation/content_class/engine_content_class_bench.exe'
$otherLog = {   # the same step refused over another file
  param($named) $imageLog | ForEach-Object { if ($_ -match 'fatal error') { "$named : fatal error LNK1136: invalid or corrupt file" } else { $_ } }
}
$imageRoot = Join-Path ([IO.Path]::GetTempPath()) "engine-linked-image-$([guid]::NewGuid().ToString('N'))"
# A build tree with the files named, the repair run over $imageLog, and what the second build answers.
function Invoke-ImageRepair([string]$Name, [string[]]$Files, [int]$Code, [string[]]$Lines) {
  $tree = Join-Path $imageRoot $Name
  foreach ($file in $Files) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent (Join-Path $tree $file)) | Out-Null
    [IO.File]::WriteAllText((Join-Path $tree $file), "bad $([IO.Path]::GetExtension($file))")
  }
  $seen = New-Object System.Collections.Generic.List[string]
  $build = {
    $seen.Add((@($benchImage, ($benchImage -replace 'exe$', 'ilk')) | Where-Object { Test-Path -LiteralPath (Join-Path $tree $_) }) -join '|')
    [pscustomobject]@{ Code = $Code; Lines = $Lines }
  }
  $built = Repair-CorruptImage -Built ([pscustomobject]@{ Code = 1; Lines = $imageLog }) -BuildDir $tree -KeptDir (Join-Path $tree 'kept') -Build $build 6>$null
  return [pscustomobject]@{ Built = $built; Builds = $seen.Count; LeftForIt = $seen -join ','; Tree = $tree }
}
try {
  Test-That 'LNK1136 on the image being linked is found, once, and is no object''s refusal' {
    (@(Find-CorruptImage ($imageLog + $imageLog)) -join '|') -eq $benchImage -and (Find-CorruptObjectError $imageLog).Count -eq 0
  }
  Test-That 'one that names a library or an object of that link is not this repair''s' {
    @(Find-CorruptImage (& $otherLog 'schemas\engine_schemas_impl.lib')).Count -eq 0 -and
      @(Find-CorruptImage (& $otherLog 'foundation\content_class\CMakeFiles\engine_content_class_bench.dir\bench\content_class_bench.cpp.obj')).Count -eq 0
  }
  Test-That 'nor one that names an image another step linked, or an archive being written' {
    @(Find-CorruptImage (& $otherLog 'foundation\io\engine_io_bench.exe')).Count -eq 0 -and
      @(Find-CorruptImage @('[3/9] Linking CXX static library core\x\engine_x.lib', 'core\x\engine_x.lib : fatal error LNK1136: invalid or corrupt file')).Count -eq 0
  }
  Test-That 'refused once: the image and its .ilk are kept, the next link finds neither, and that build is the answer' {
    $r = Invoke-ImageRepair 'once' @($benchImage, ($benchImage -replace 'exe$', 'ilk'), ($benchImage -replace 'exe$', 'pdb')) 0 @('[1/1] Linking CXX executable foundation\content_class\engine_content_class_bench.exe')
    $r.Built.Code -eq 0 -and $r.Built.Again.Count -eq 0 -and $r.Builds -eq 1 -and $r.LeftForIt -eq '' -and
      (Get-Content -Raw -LiteralPath (Join-Path $r.Tree "kept/$benchImage")) -eq 'bad .exe' -and
      (Get-Content -Raw -LiteralPath (Join-Path $r.Tree "kept/$($benchImage -replace 'exe$', 'ilk')")) -eq 'bad .ilk' -and
      (Test-Path -LiteralPath (Join-Path $r.Tree ($benchImage -replace 'exe$', 'pdb')))
  }
  Test-That 'both already gone, as after both refusals of 2026-12-24, is no error of the move' {
    $r = Invoke-ImageRepair 'gone' @('build.ninja') 0 @()
    $r.Built.Code -eq 0 -and $r.Builds -eq 1 -and -not (Test-Path -LiteralPath (Join-Path $r.Tree 'kept'))
  }
  Test-That 'refused twice: built once more and no third time, and the image is named' {
    $r = Invoke-ImageRepair 'twice' @($benchImage) 1 $imageLog
    $r.Built.Code -eq 1 -and $r.Builds -eq 1 -and ($r.Built.Again -join '|') -eq $benchImage
  }
}
finally { Remove-Item -LiteralPath $imageRoot -Recurse -Force -ErrorAction SilentlyContinue }

# What a repair found, and a second refusal (T377). The lines are the build's of 2026-12-21, shortened:
# two links refused and others of the same library finishing beside them; then, the object compiled
# again, a third link refused while a fourth took the same library.
$nightLog = @(
  '[761/832] Linking CXX executable domain\protocol\engine_protocol_tests.exe',
  '[762/832] Linking CXX executable domain\audio\engine_audio_tests.exe',
  'FAILED: [code=4294967295] domain/audio/engine_audio_tests.exe ',
  'LINK Pass 1: command "link.exe /nologo /out:domain\audio\engine_audio_tests.exe /WHOLEARCHIVE:schemas\engine_schemas_impl.lib" failed (exit code 1236) with the following output:',
  'engine_schemas_impl.lib(heightfield.cpp.obj) : fatal error LNK1236: corrupt or invalid COFF sections',
  '',
  '[763/832] Linking CXX executable domain\scene_gen\engine_scene_gen_bench.exe',
  '[764/832] Linking CXX executable domain\audio\engine_audio_bench.exe',
  'FAILED: [code=4294967295] domain/audio/engine_audio_bench.exe ',
  'engine_schemas_impl.lib(heightfield.cpp.obj) : fatal error LNK1236: corrupt or invalid COFF sections',
  '[766/832] Linking CXX executable domain\gfx\engine_gfx_tests.exe',
  'ninja: build stopped: subcommand failed.')
$againRefused = @(
  '[64/90] Linking CXX executable systems\audio_system\engine_audio_system_tests.exe',
  'FAILED: [code=4294967295] systems/audio_system/engine_audio_system_tests.exe ',
  'LINK Pass 1: command "link.exe /nologo /WHOLEARCHIVE:schemas\engine_schemas_impl.lib" failed (exit code 1236) with the following output:',
  'engine_schemas_impl.lib(heightfield.cpp.obj) : fatal error LNK1236: corrupt or invalid COFF sections')
$againLog = $againRefused + @('[65/90] Linking CXX executable systems\audio_system\engine_audio_system_bench.exe', 'ninja: build stopped: subcommand failed.')
$usersQuery = @(
  'schemas/engine_schemas_impl.lib:',
  '  input: CXX_STATIC_LIBRARY_LINKER__engine_schemas_impl_Debug',
  '    schemas/CMakeFiles/engine_schemas_impl.dir/generated/schemas/src/heightfield.cpp.obj',
  '  outputs:',
  '    domain/protocol/engine_protocol_tests.exe',
  '    domain/audio/engine_audio_tests.exe',
  '    systems/audio_system/engine_audio_system_tests.exe',
  '    systems/audio_system/engine_audio_system_bench.exe')
$askUsers = { param($t) $usersQuery }
$schemasLib = 'schemas\engine_schemas_impl.lib'

Test-That 'ninja''s query gives what uses a target, without its inputs' {
  $u = @(ConvertFrom-NinjaQueryOutput $usersQuery)
  $u.Count -eq 4 -and $u[0] -eq 'domain/protocol/engine_protocol_tests.exe' -and @(ConvertFrom-NinjaQueryOutput @('x:', '  input: phony', '    y')).Count -eq 0
}
Test-That 'a build''s links: which were refused, which went through, and which were running at the first refusal' {
  $l = Get-LinkResult $nightLog
  ($l.Linked -join '|') -eq 'domain/protocol/engine_protocol_tests.exe|domain/scene_gen/engine_scene_gen_bench.exe|domain/gfx/engine_gfx_tests.exe' -and
    (@($l.Refused | ForEach-Object { $_.Output }) -join '|') -eq 'domain/audio/engine_audio_tests.exe|domain/audio/engine_audio_bench.exe' -and
    $l.Refused[1].Named -eq 'engine_schemas_impl.lib(heightfield.cpp.obj)' -and
    ($l.Beside -join '|') -eq 'domain/scene_gen/engine_scene_gen_bench.exe|domain/audio/engine_audio_bench.exe|domain/gfx/engine_gfx_tests.exe'
}
Test-That 'a second refusal of an object another link has just taken is linked once more alone' {
  $r = Get-LoneLinkRetry -Lines $againLog -Earlier $nightLog -Rebuilt @($schemasLib) -Query $askUsers
  ($r.Targets -join '|') -eq 'systems/audio_system/engine_audio_system_tests.exe' -and
    ($r.Elsewhere -join '|') -eq 'systems/audio_system/engine_audio_system_bench.exe'
}
Test-That 'not when nothing has linked it since the repair built it: a link before the repair took other bytes' {
  $r = Get-LoneLinkRetry -Lines $againRefused -Earlier $nightLog -Rebuilt @($schemasLib) -Query $askUsers
  $r.Targets.Count -eq 0 -and $r.Reason -match 'no other link has taken engine_schemas_impl\.lib\(heightfield\.cpp\.obj\)'
}
Test-That 'a link before the repair counts for a library the repair did not touch, and only one that uses it' {
  $r = Get-LoneLinkRetry -Lines $againRefused -Earlier $nightLog -Rebuilt @('systems\scene_collision\engine_scene_collision_impl.lib') -Query $askUsers
  $r.Targets.Count -eq 1 -and ($r.Elsewhere -join '|') -eq 'domain/protocol/engine_protocol_tests.exe'
}
Test-That 'and not when anything else failed, or nothing was refused' {
  $mixed = Get-LoneLinkRetry -Lines ($againLog + @('FAILED: [code=2] core/x/CMakeFiles/x.dir/a.cpp.obj ')) -Earlier @() -Rebuilt @($schemasLib) -Query $askUsers
  $plain = Get-LoneLinkRetry -Lines @('FAILED: [code=2] core/x/CMakeFiles/x.dir/a.cpp.obj ', 'a.cpp(3): error C2065: x') -Earlier @() -Rebuilt @() -Query $askUsers
  $mixed.Targets.Count -eq 0 -and $mixed.Reason -match 'a\.cpp\.obj failed for another reason' -and
    $plain.Targets.Count -eq 0 -and $plain.Reason -match 'no link was refused'
}

# Objects and an archive made byte by byte: a 20-byte header, a 40-byte row and four bytes of data a
# section, one symbol and an empty string table. Two sections are 130 bytes: the data at 100, the
# symbol at 108, the strings at 126.
function New-ObjectBytes([int]$Count, [uint32]$Stamp = 0x6b29dc25, [byte]$Fill = 1) {
  $buffer = [System.IO.MemoryStream]::new()
  $writer = [System.IO.BinaryWriter]::new($buffer)
  $data = 20 + 40 * $Count
  $writer.Write([uint16]0x8664); $writer.Write([uint16]$Count); $writer.Write([uint32]$Stamp)
  $writer.Write([uint32]($data + 4 * $Count)); $writer.Write([uint32]1); $writer.Write([uint32]0)
  for ($i = 0; $i -lt $Count; $i++) {
    $writer.Write([System.Text.Encoding]::ASCII.GetBytes('.text$mn'))
    foreach ($word in @(0, 0, 4, ($data + 4 * $i), 0, 0, 0, 0x60000020)) { $writer.Write([uint32]$word) }
  }
  for ($i = 0; $i -lt 4 * $Count; $i++) { $writer.Write([byte]$Fill) }
  $writer.Write([byte[]]::new(18)); $writer.Write([uint32]4)
  $writer.Flush()
  return , $buffer.ToArray()
}
function New-ArchiveBytes([object[]]$Members) {
  $buffer = [System.IO.MemoryStream]::new()
  $ascii = [System.Text.Encoding]::ASCII
  $buffer.Write($ascii.GetBytes("!<arch>`n"), 0, 8)
  foreach ($member in $Members) {
    [byte[]]$body = $member.Bytes
    $header = $member.Name.PadRight(16) + '0'.PadRight(12) + ''.PadRight(12) + '100644'.PadRight(8) + "$($body.Length)".PadRight(10) + [char]0x60 + "`n"
    $buffer.Write($ascii.GetBytes($header), 0, 60)
    $buffer.Write($body, 0, $body.Length)
    if ($body.Length % 2) { $buffer.WriteByte(0x0a) }
  }
  return , $buffer.ToArray()
}
function New-ByteStream([byte[]]$Bytes) { return [System.IO.MemoryStream]::new($Bytes) }

$whole = New-ObjectBytes 2
Test-That 'a whole object is well formed, and its header says its sections and its time' {
  $f = Read-CoffFacts (New-ByteStream $whole)
  $whole.Length -eq 130 -and $f.Size -eq 130 -and $f.Sections -eq 2 -and $f.Stamp -eq 0x6b29dc25 -and -not $f.BigObject -and $f.Problem -eq ''
}
Test-That 'one cut short says which table or section runs past its end, wherever the cut falls' {
  $cut = { param($n) (Read-CoffFacts (New-ByteStream ([byte[]]$whole[0..($n - 1)]))).Problem }
  $long = [byte[]]$whole.Clone()
  $long[126] = 200
  (& $cut 129) -eq 'its symbol table ends past the file' -and (& $cut 102) -eq 'section 1''s data ends past the file' -and
    (& $cut 30) -eq 'its section table ends past the file' -and (& $cut 10) -eq 'shorter than a COFF header' -and
    (Read-CoffFacts (New-ByteStream $long)).Problem -eq 'its string table ends past the file' -and
    (Read-CoffFacts (New-ByteStream ([byte[]]::new(130)))).Problem -eq 'its header names no section'
}
Test-That 'a /bigobj header is read by its own layout' {
  $big = [byte[]]::new(96)   # the 56-byte header and one empty section's row
  $big[2] = 0xff; $big[3] = 0xff; $big[4] = 2; $big[6] = 0x64; $big[7] = 0x86; $big[8] = 7; $big[44] = 1
  $f = Read-CoffFacts (New-ByteStream $big)
  $f.BigObject -and $f.Sections -eq 1 -and $f.Stamp -eq 7 -and $f.StampAt -eq 8 -and $f.Problem -eq ''
}
$longNames = [System.Text.Encoding]::ASCII.GetBytes("a\x.dir\one.cpp.obj`0a\x.dir\two.cpp.obj`0")   # the second at 20
$library = New-ArchiveBytes @(
  @{ Name = '/'; Bytes = [byte[]](0, 0, 0) }, @{ Name = '//'; Bytes = $longNames },
  @{ Name = '/0'; Bytes = (New-ObjectBytes 1) }, @{ Name = '/20'; Bytes = $whole }, @{ Name = 'three.obj/'; Bytes = $whole })
Test-That 'a library''s member is found by its file name, long or short, past an odd member''s padding' {
  $two = @(Find-LibraryMember (New-ByteStream $library) 'two.cpp.obj')
  $f = Read-CoffFacts (New-ByteStream $library) $two[0].Offset $two[0].Size
  $two.Count -eq 1 -and $two[0].Size -eq 130 -and $f.Sections -eq 2 -and $f.Problem -eq '' -and
    @(Find-LibraryMember (New-ByteStream $library) 'three.obj').Count -eq 1 -and @(Find-LibraryMember (New-ByteStream $library) 'four.obj').Count -eq 0 -and
    @(Find-LibraryMember (New-ByteStream $whole) 'two.cpp.obj').Count -eq 0
}
Test-That 'the finding of 2026-12-21: whole, the library''s own bytes, and compiled again the same but for its time stamp' {
  $f = Compare-KeptObject (New-ByteStream $whole) (New-ByteStream $library) 'two.cpp.obj' (New-ByteStream (New-ObjectBytes 2 0x6b29df24))
  $f.member.same_as_object -and $f.only_time_stamp -and $f.first_difference -eq 4 -and $f.bytes_different -eq 2 -and
    $f.object.compiled -eq '2026-12-22T02:10:45Z' -and
    (Format-KeptObject 'two.cpp.obj' $f) -eq 'build: two.cpp.obj as refused: 130 B, 2 sections, well formed; its library held the same bytes; compiled again: 130 B, 2 sections, well formed, the same but for its time stamp'
}
Test-That 'and one that did differ says where, and that its library held a short member' {
  $short = New-ArchiveBytes @(, @{ Name = 'two.cpp.obj/'; Bytes = [byte[]]$whole[0..101] })
  $f = Compare-KeptObject (New-ByteStream $whole) (New-ByteStream $short) 'two.cpp.obj' (New-ByteStream (New-ObjectBytes 2 0x6b29dc25 2))
  -not $f.member.same_as_object -and -not $f.only_time_stamp -and $f.first_difference -eq 100 -and $f.bytes_different -eq 8 -and
    (Format-KeptObject 'two.cpp.obj' $f) -match 'its library held others: 102 B, 2 sections, section 1''s data ends past the file; .*8 bytes different, the first at 100$'
}
Test-That 'a library cut short inside the refused member is not the same bytes, and says that it was cut' {
  $cutLibrary = [byte[]]$library[0..477]   # the member's 130 bytes begin at 378, so 100 of them are left
  $f = Compare-KeptObject (New-ByteStream $whole) (New-ByteStream $cutLibrary) 'two.cpp.obj' $null
  $d = Compare-StreamBytes (New-ByteStream $whole) 0 (New-ByteStream $cutLibrary) 378 130 4
  -not $f.member.same_as_object -and $f.member.bytes -eq 130 -and $f.member.problem -eq 'its member runs past the library''s end' -and
    $null -eq $f.member.compiled -and $f.object.problem -eq '' -and $d.First -eq 100 -and $d.FirstPastStamp -eq 100 -and $d.Different -eq 1 -and
    (Format-KeptObject 'two.cpp.obj' $f) -match 'its library held others: 130 B, 0 sections, its member runs past the library''s end; not compiled again$'
}
Test-That 'a link command is whole when its last incremental switch says so, and unknown when it has none' {
  $line = 'cmd.exe /C "cd . && cmake.exe -E vs_link_exe -- link.exe /nologo a.obj /out:a.exe /debug /INCREMENTAL /subsystem:console'
  (Test-WholeLink @($line)) -eq $false -and (Test-WholeLink @('cl.exe /c a.cpp', "$line /INCREMENTAL:NO a.lib""", '')) -eq $true -and
    (Test-WholeLink @("$line /INCREMENTAL:NO /INCREMENTAL")) -eq $false -and
    $null -eq (Test-WholeLink @('link.exe /nologo /out:x\INCREMENTAL.exe')) -and $null -eq (Test-WholeLink @())
}
Test-That 'an image had linked before when its PDB or its .ilk is older than the build, not when its PDB is newer, and otherwise nobody knows' {
  $began = [DateTime]::new(2026, 12, 21, 21, 8, 36, [DateTimeKind]::Utc)
  $older = $began.AddDays(-1)
  $newer = $began.AddMinutes(1)
  $told = @((Test-LinkedBefore $older $null $began), (Test-LinkedBefore $null $older $began), (Test-LinkedBefore $newer $older $began),
            (Test-LinkedBefore $newer $null $began), (Test-LinkedBefore $newer $newer $began),
            (Test-LinkedBefore $null $newer $began), (Test-LinkedBefore $null $null $began))
  (@($told | ForEach-Object { if ($null -eq $_) { 'unknown' } elseif ($_) { 'yes' } else { 'no' } }) -join ' ') -eq 'yes yes yes no no unknown unknown'
}
Test-That 'an object linked directly and not compiled again says only what it is' {
  $f = Compare-KeptObject (New-ByteStream $whole) $null 'two.cpp.obj' $null
  $null -eq $f.member -and $null -eq $f.again -and
    (Format-KeptObject 'two.cpp.obj' $f) -eq 'build: two.cpp.obj as refused: 130 B, 2 sections, well formed; not compiled again'
}
Test-That 'tools/dev.ps1 build reads the refused images before it moves anything, writes found.json, and links alone at one job' {
  $dev = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'dev.ps1')
  $dev.IndexOf('Get-RefusedImage $links') -gt 0 -and $dev.IndexOf('Get-RefusedImage $links') -lt $dev.IndexOf('Move-Item -LiteralPath $from') -and
    $dev -match "'--parallel', '1', '--target'\) \+ \`$lone\.Targets" -and $dev -match "'found\.json'" -and
    $dev -match 'Get-LoneLinkRetry -Lines \$again\.Lines -Earlier \$built\.Lines'
}
Test-That 'and no reading of a refusal can stop the repair or the lone link, or keep a file from the linker' {
  $dev = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'dev.ps1')
  $dev -match 'try \{\s+\$links = Get-LinkResult \$built\.Lines' -and $dev -match 'try \{\s+\$lone = Get-LoneLinkRetry [^\r\n]+\s+\}\s+catch' -and
    $dev -match 'try \{\s+\$secondLinks = Get-LinkResult \$again\.Lines' -and
    $dev -match '\[System\.IO\.FileShare\]''ReadWrite, Delete''' -and $dev -notmatch 'File\]::OpenRead'
}

# --- the GPU server's trees: remote-build.ps1 -Prune -Stale (tools/lib/RemoteTrees.psm1) ---------------
#
# Here for the reason the Windows compiler cache is: tools.linux_build is the CTest test these
# scripts' sweeps already have. No server is contacted.

Import-Module (Join-Path $PSScriptRoot 'lib/RemoteTrees.psm1') -Force
$alive = 'D:\work\engine\.claude\worktrees\agent-alive'
$gone = 'D:\work\engine\.claude\worktrees\agent-gone'
$main = 'D:\work\engine'
Test-That 'the tree id is remote-build.ps1''s: the checkout path lower-cased, as the volume id is' {
  (Get-RemoteTreeId $main) -eq (Get-CheckoutVolumeId $main) -and (Get-RemoteTreeId 'D:\WORK\Engine') -eq (Get-RemoteTreeId $main)
}
$idUnknown = 'cf43458762cb'
$listing = @(
  "T|$(Get-RemoteTreeId $alive)|2000000000|7200||",                        # no marker, matched by id
  "T|$(Get-RemoteTreeId 'D:\x\old')|2100000000|86400|$gone|BOX",            # marker, checkout gone
  "T|$(Get-RemoteTreeId $main)|2200000000|86400|$main|BOX",                 # marker, checkout here
  "T|$idUnknown|1900000000|86400||",                                        # nothing names it
  "T|3811bb688fd9|1800000000|120||",                                        # a build is writing it
  "T|aaaaaaaaaaaa|1700000000|86400|C:\laptop\game_engine|LAPTOP",            # another machine's
  'T|../../etc|1|86400||', 'T|ABCDEF012345|1|86400||', 'noise', ''          # never trees
)
$trees = ConvertFrom-RemoteTreeListing -Lines $listing
Test-That 'the listing parses to trees, and only twelve lower-case hex digits name one' {
  $trees.Count -eq 6 -and $trees[1].Root -eq $gone -and $trees[1].Host -eq 'BOX' -and $trees[0].Bytes -eq 2e9 -and $trees[4].AgeSeconds -eq 120
}
$isHere = { param($p) $p -in @($alive, $main) }
$byId = { param($vs, $id) $vs | Where-Object { $_.Id -eq $id } | Select-Object -First 1 }
$vs = Get-RemoteTreeVerdict -Trees $trees -Checkouts @($alive, $main) -ThisHost 'BOX' -Present $isHere
Test-That 'a marker naming a checkout gone from disk is stale, one naming a checkout here is kept' {
  (& $byId $vs (Get-RemoteTreeId 'D:\x\old')).Stale -and -not (& $byId $vs (Get-RemoteTreeId $main)).Stale
}
Test-That 'a tree with no marker is kept when its id is a checkout on disk, and stale when nothing names it' {
  $k = & $byId $vs (Get-RemoteTreeId $alive)
  -not $k.Stale -and $k.Root -eq $alive -and (& $byId $vs $idUnknown).Stale
}
Test-That 'a tree touched in the last hour and another machine''s are kept whatever else is true' {
  -not (& $byId $vs '3811bb688fd9').Stale -and -not (& $byId $vs 'aaaaaaaaaaaa').Stale -and (& $byId $vs 'aaaaaaaaaaaa').Why -match 'LAPTOP'
}
Test-That '-KeepUnknown keeps what nothing names and nothing else changes' {
  $k = Get-RemoteTreeVerdict -Trees $trees -Checkouts @($alive, $main) -ThisHost 'BOX' -Present $isHere -KeepUnknown
  -not (& $byId $k $idUnknown).Stale -and (& $byId $k (Get-RemoteTreeId 'D:\x\old')).Stale -and @($k | Where-Object Stale).Count -eq 1
}
Test-That 'the listing script reads only ~/game_engine-remote and twelve-hex names' {
  $s = Get-RemoteTreeListingScript
  $s -match 'cd "\$HOME/game_engine-remote"' -and $s -match '\?{12}' -and $s -notmatch 'rm ' -and $s -notmatch 'ccache'
}

# --- the GPU server that never answers: remote-build.ps1's reach step (tools/lib/RemoteSsh.psm1) --------
#
# Three rows' runs sat at "reaching titanxp" for hours: ssh with ConnectTimeout and no keepalive
# waits for ever on a server that sends its banner and then says nothing. The server here is a
# listener of this test's own on 127.0.0.1 (loopback only: no firewall prompt, AGENTS.md's listener
# rule), which accepts, sends a banner, and is silent; no real host is contacted. Where ssh is not
# on PATH the two cases say so and pass, as the docker case above does where docker is missing.

Import-Module (Join-Path $PSScriptRoot 'lib/RemoteSsh.psm1') -Force
$sshExe = Get-Command ssh -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
# Starts what $start returns (a ProcessStartInfo, given the port) against a server that answers with
# a banner and then nothing, until it exits or $deadline seconds pass; stopped then. The process's
# exit code, whether it was still running at the deadline, its seconds, and how many connections
# the server took. With -Log, $start returns a process it has started itself, its output in that file
# and <Log>.err (Start-TestChild).
function Invoke-AgainstSilentServer([scriptblock]$start, [int]$deadline, [string]$Log = '') {
  $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
  $listener.Start()
  $clients = New-Object System.Collections.Generic.List[object]
  try {
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    if ($Log) { $p = & $start $listener.LocalEndpoint.Port } else {
      $psi = & $start $listener.LocalEndpoint.Port
      $psi.UseShellExecute = $false
      $psi.RedirectStandardOutput = $true
      $psi.RedirectStandardError = $true
      $p = [System.Diagnostics.Process]::Start($psi)
      $out = $p.StandardOutput.ReadToEndAsync()
      $err = $p.StandardError.ReadToEndAsync()
    }
    $banner = [System.Text.Encoding]::ASCII.GetBytes("SSH-2.0-OpenSSH_9.6`r`n")
    while (-not $p.HasExited -and $watch.Elapsed.TotalSeconds -lt $deadline) {
      if ($listener.Pending()) {
        $c = $listener.AcceptTcpClient()
        $c.GetStream().Write($banner, 0, $banner.Length)
        $clients.Add($c)   # held open and never written again: the silence is the case
      }
      $null = $p.WaitForExit(100)
    }
    $hung = -not $p.HasExited
    if ($hung) { try { $p.Kill($true) } catch { } }
    $p.WaitForExit()
    $seconds = $watch.Elapsed.TotalSeconds
    $said = if ($Log) { [IO.File]::ReadAllText($Log) + "`n" + [IO.File]::ReadAllText("$Log.err") } else { $out.Result + "`n" + $err.Result }
    $text = @(($said -split "`r?`n") | Where-Object { $_.Trim() })
    return [pscustomobject]@{ Code = $(if ($hung) { $null } else { $p.ExitCode }); Hung = $hung; Seconds = $seconds; Accepted = $clients.Count; Lines = $text }
  } finally {
    foreach ($c in $clients) { $c.Dispose() }
    $listener.Stop()
  }
}

if (-not $sshExe) {
  Test-That 'remote-build''s reach step against a silent server: not run, no ssh on PATH' { $true }
} else {
  Test-That 'every connection carries a keepalive, and with it ssh gives a silent server up by itself' {
    $opts = Get-RemoteSshOptions
    $defaults = ($opts -join ' ')
    # The same options with a two-second keepalive, so the case takes seconds and not the minute the
    # defaults allow; what is held is that ssh, not this test, ends the wait.
    $short = Get-RemoteSshOptions -AliveSeconds 1 -AliveCount 2
    $r = Invoke-AgainstSilentServer {
      param($port)
      $psi = [System.Diagnostics.ProcessStartInfo]::new($sshExe.Source)
      foreach ($a in ($short + @("ssh://127.0.0.1:$port", 'true'))) { $psi.ArgumentList.Add($a) }
      $psi
    } 30
    $defaults -match 'BatchMode=yes' -and $defaults -match 'ConnectTimeout=20' -and $defaults -match 'ServerAliveInterval=15' -and
      $defaults -match 'ServerAliveCountMax=4' -and $r.Accepted -ge 1 -and -not $r.Hung -and $r.Code -ne 0 -and $r.Seconds -lt 20
  }
  # Removed after the check and not in it: the check's own end reads the child's mark, beside its log.
  $reachDir = Join-Path ([IO.Path]::GetTempPath()) "engine-remote-reach-$([guid]::NewGuid().ToString('N'))"
  New-Item -ItemType Directory -Force -Path $reachDir | Out-Null
  $reachLog = Join-Path $reachDir 'reach.log'
  Test-That 'remote-build.ps1 gives a silent server up at -ReachSeconds: one line, exit 69, ssh stopped' {
    $pwshExe = (Get-Process -Id $PID).Path
    $remote = Join-Path $PSScriptRoot 'remote-build.ps1'
    $r = Invoke-AgainstSilentServer {
      param($port)
      Start-TestChild -Script $remote -ArgumentList '-Host', "ssh://127.0.0.1:$port", '-ReachSeconds', '3', '-ReachAttempts', '1' -Log $reachLog -HostPath $pwshExe
    } 60 $reachLog
    $last = @($r.Lines | Where-Object { $_ -match '^remote-build: ' })
    $r.Accepted -ge 1 -and -not $r.Hung -and $r.Code -eq 69 -and $r.Seconds -lt 45 -and $last.Count -eq 1 -and
      $last[0] -match 'not reachable' -and ($r.Lines -match 'no answer within 3 s') -and
      -not ($r.Lines -match 'ScriptStackTrace|CategoryInfo|Line \||At .*:\d+ char:')
  }
  Remove-Item -Recurse -Force -LiteralPath $reachDir -ErrorAction SilentlyContinue
}

# --- remote-build.ps1 -DryRun: the shaders first, at a job count the server's memory allows (F31) -------
#
# The script one connection would run, printed and never sent. ssh and scp on PATH are stand-ins of
# this test's own that leave a file behind if anything starts them, so a dry run that connected
# would show. The job count is POSIX sh computed on the server; the function that computes it is a
# function of its arguments, so it is run here through a local sh with free-memory figures of the
# test's own, where a sh is found (Git for Windows ships one; every Linux has one).

$remoteScript = Join-Path $PSScriptRoot 'remote-build.ps1'
$standIns = Join-Path ([IO.Path]::GetTempPath()) "engine-remote-dryrun-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $standIns | Out-Null
$started = Join-Path $standIns 'started.txt'
foreach ($tool in @('ssh', 'scp')) {
  if ($IsWindows) {
    Set-Content -Path (Join-Path $standIns "$tool.cmd") -Value "@echo $tool>> `"%~dp0started.txt`"" -Encoding ascii
  } else {
    $p = Join-Path $standIns $tool
    Set-Content -Path $p -Value "#!/bin/sh`necho $tool >> `"`$(dirname `"`$0`")/started.txt`"" -Encoding ascii
    & chmod +x $p
  }
}
function Invoke-RemoteDryRun([string[]]$arguments) {
  $savedPath = $env:PATH
  $env:PATH = $standIns + [IO.Path]::PathSeparator + $env:PATH
  try { $r = Invoke-TestScript $remoteScript @arguments }
  finally { $env:PATH = $savedPath }
  return [pscustomobject]@{ Code = $r.Code; Lines = $r.AllLines }
}
$ceilingLine = Select-String -Path (Join-Path $PSScriptRoot '../cmake/EngineShaderCosts.cmake') -Pattern '^\s*set\(ENGINE_SHADER_PEAK_CEILING_MB\s+(\d+)\)' | Select-Object -First 1
$ceiling = if ($ceilingLine) { $ceilingLine.Matches[0].Groups[1].Value } else { 'none' }
$dry = Invoke-RemoteDryRun @('-Host', 'no-such-host.invalid', '-DryRun')
function Find-Line([string[]]$lines, [string]$pattern) { for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i] -match $pattern) { return $i } }; return -1 }

Test-That 'remote-build -DryRun: exit 0, and nothing started ssh or scp' { $dry.Code -eq 0 -and -not (Test-Path $started) }
Test-That 'remote-build -DryRun: every shader before the build, at $shader_jobs and not at the build''s jobs' {
  $shaders = Find-Line $dry.Lines '^cmake --build --preset \S+ --target engine_shaders_all -j "\$shader_jobs" '
  $all = Find-Line $dry.Lines '^cmake --build --preset \S+ -j \$\(nproc\) '
  $set = Find-Line $dry.Lines '^shader_jobs=\$\(shader_jobs '
  $set -ge 0 -and $shaders -gt $set -and $all -gt $shaders -and
    -not ($dry.Lines -match 'engine_shaders_all -j \$\(nproc\)')
}
Test-That 'remote-build -DryRun: the shader jobs are the server''s MemAvailable over the ceiling build.shader_pool holds, at most nproc' {
  $line = $dry.Lines[(Find-Line $dry.Lines '^shader_jobs=\$\(shader_jobs ')]
  $line -match 'MemAvailable' -and $line -match '/proc/meminfo' -and $line -match " $ceiling \`$\(nproc\)\)$"
}
Test-That 'remote-build -DryRun -Jobs 6: the shader step''s cap is 6' {
  $r = Invoke-RemoteDryRun @('-Host', 'no-such-host.invalid', '-DryRun', '-Jobs', '6')
  $r.Code -eq 0 -and ($r.Lines -match "^shader_jobs=\`$\(shader_jobs .* $ceiling 6\)$") -and ($r.Lines -match '^cmake --build --preset \S+ -j 6 ')
}
Test-That 'remote-build -DryRun -Prune and a build''s -WhatIf are refused' {
  $a = Invoke-RemoteDryRun @('-Host', 'no-such-host.invalid', '-DryRun', '-Prune')
  $b = Invoke-RemoteDryRun @('-Host', 'no-such-host.invalid', '-WhatIf')
  $a.Code -ne 0 -and ($a.Lines -match '-DryRun prints a build') -and $b.Code -ne 0 -and ($b.Lines -match '-WhatIf applies to -Prune only') -and
    -not (Test-Path $started)
}
$shExe = Get-Command sh -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 | ForEach-Object Source
if (-not $shExe -and $IsWindows) {
  $gitExe = Get-Command git -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 | ForEach-Object Source
  if ($gitExe) {
    $candidate = Join-Path (Split-Path (Split-Path $gitExe)) 'usr/bin/sh.exe'
    if (Test-Path $candidate) { $shExe = $candidate }
  }
}
$jobsFunction = $dry.Lines[(Find-Line $dry.Lines '^shader_jobs\(\) \{')]
if (-not $shExe) {
  Test-That 'the shader step''s job count over figures of the test''s own: not run, no sh found' { $true }
} else {
  Test-That 'the shader step''s job count: free MiB over the ceiling, at least 1, at most the build''s jobs' {
    $jobs = foreach ($case in @('18700 4096 16', '3000 4096 16', '200000 4096 16', '"" 4096 16', '9000 4096 1')) {
      "$(& $shExe -c "$jobsFunction; shader_jobs $case")".Trim()
    }
    ($jobs -join ',') -eq '4,1,16,1,1'
  }
}

# --- remote-build.ps1: the filter reaches the server's ctest as text (roadmap T303) ---------------------
#
# Until 2026-12-05 the filter went into the script ssh hands the server's shell between bare single
# quotes, as linux-build.ps1's did before T299, and -Preset went in unchecked. The cases are over
# -DryRun's printed script, with the stand-in ssh and scp above on PATH, and over the script's text:
# nothing here reaches a server, and the server's sh is stood in for by T299's reader of the shell's
# grammar, which runs nothing. The filter is T299's: a single and a double quote, a semicolon, $(, a
# backtick, spaces, a comment, a newline and a trailing backslash.

function Invoke-RemoteDryRunText([string[]]$arguments) {
  $PSNativeCommandArgumentPassing = 'Standard'
  $r = Invoke-RemoteDryRun $arguments
  return [pscustomobject]@{ Code = $r.Code; Lines = $r.Lines; Text = ($r.Lines -join "`n") }
}
# The test step as the server's sh would read it: from the ctest line to the line before status=$?.
function Read-RemoteTestStep([string]$text) {
  $m = [regex]::Match($text, '(?ms)^(ctest --preset .*?)\nstatus=\$\?$')
  if (-not $m.Success) { throw 'the dry run printed no ctest step' }
  return ConvertFrom-ShellText -Text $m.Groups[1].Value
}
$t303Args = @('-Host', 'no-such-host.invalid', '-DryRun', '-Test')
$t303Hostile = Invoke-RemoteDryRunText ($t303Args + @('-Filter', $hostileFilter, '-Repeat', '3'))
$t303Plain = Invoke-RemoteDryRunText ($t303Args + @('-Filter', '^tools\.', '-Repeat', '3'))
function Test-RemoteRefusal([string[]]$arguments, [string]$names) {
  $PSNativeCommandArgumentPassing = 'Standard'
  $r = Invoke-RemoteDryRun $arguments
  $lines = @($r.Lines | Where-Object { $_.Trim() })
  $r.Code -eq 1 -and $lines.Count -eq 1 -and $lines[0] -cmatch $names -and -not (Test-Path $started) -and
    -not ($lines -match 'ScriptStackTrace|CategoryInfo|Line \||At .*:\d+ char:')
}

Test-That 'T303: the reader sees remote-build''s old splice of that filter, as text, run more than ctest' {
  # The line as remote-build.ps1 wrote it before 2026-12-05: the "before", never run.
  $old = ConvertFrom-ShellText -Text "ctest --preset linux-server -R '$hostileFilter'"
  $old.Commands.Count -gt 1 -and $old.Other.Count -gt 0
}
Test-That 'T303: -DryRun -Test -Filter <that filter> -Repeat 3: ctest is the step''s one command, the filter one argument of the same characters' {
  $step = Read-RemoteTestStep $t303Hostile.Text
  $t303Hostile.Code -eq 0 -and -not (Test-Path $started) -and $step.Other.Count -eq 0 -and $step.Commands.Count -eq 1 -and
    (Test-SameList $step.Commands[0] @('ctest', '--preset', 'linux-server', '-R', $hostileFilter, '--repeat', 'until-fail:3'))
}
Test-That 'T303: the printed script differs from a plain filter''s in the ctest step alone' {
  $split = {
    param($text)
    $m = [regex]::Match($text, '(?ms)^ctest --preset .*?\nstatus=\$\?$')
    @($text.Substring(0, $m.Index), $text.Substring($m.Index + $m.Length))
  }
  $a = & $split $t303Hostile.Text
  $b = & $split $t303Plain.Text
  $t303Plain.Code -eq 0 -and $a[0] -ceq $b[0] -and $a[1] -ceq $b[1] -and $a[0].Contains('cmake --preset linux-server ') -and
    $a[1].Contains('exit $status')
}
Test-That 'T303: no filter, or an empty one, writes no -R; no -Repeat writes no --repeat; without -Test there is no ctest' {
  $none = Invoke-RemoteDryRunText $t303Args
  $empty = Invoke-RemoteDryRunText ($t303Args + @('-Filter', ''))
  $noTest = Invoke-RemoteDryRunText @('-Host', 'no-such-host.invalid', '-DryRun')
  $none.Code -eq 0 -and $empty.Code -eq 0 -and $noTest.Code -eq 0 -and
    (Test-SameList (Read-RemoteTestStep $none.Text).Commands[0] @('ctest', '--preset', 'linux-server')) -and
    (Test-SameList (Read-RemoteTestStep $empty.Text).Commands[0] @('ctest', '--preset', 'linux-server')) -and
    $noTest.Text -notmatch '(?m)^ctest ' -and $noTest.Text -match '(?m)^status=0$'
}
Test-That 'T303: a -Preset that is not a Linux preset of CMakePresets.json: one line, exit 1, nothing started' {
  (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'linux-nope') '^remote-build: -Preset is a Linux preset of CMakePresets\.json: .*linux-server') -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'msvc-debug') '^remote-build: -Preset is ') -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'linux-server; true') '^remote-build: -Preset is ') -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', "linux-server`n") '^remote-build: -Preset is ') -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'Linux-Server') '^remote-build: -Preset is ')
}
Test-That 'T303: -Repeat that is not a whole number from 1 to 9999, and -Filter or -Repeat without -Test: one line, exit 1' {
  $refusals = foreach ($bad in @('0', '2.5', 'x', '-3', '10000', ' 3')) {
    Test-RemoteRefusal ($t303Args + @("-Repeat:$bad")) '^remote-build: -Repeat is how many times each test may run: a whole number from 1 to 9999$'
  }
  @($refusals | Where-Object { -not $_ }).Count -eq 0 -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Filter', 'tools') '^remote-build: -Filter is a -Test option') -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Repeat', '3') '^remote-build: -Repeat is a -Test option')
}
Test-That 'T303: a -Host that is not a name (a space, ;, $(, a backtick, a quote, a newline, a leading dash): one line, exit 1' {
  $bt = [string][char]96
  $refusals = foreach ($bad in @('titan xp', 'titanxp;true', 'x$(id)', ('x' + $bt + 'id' + $bt), "titan'xp", "titanxp`nid", '-oProxyCommand=none')) {
    Test-RemoteRefusal @("-Host:$bad", '-DryRun') '^remote-build: -Host is an ssh alias: '
  }
  # And the names the tree's own pages and cases use are names.
  $names = foreach ($good in @('titanxp', 'no-such-host.invalid', 'stand-in-host', 'ssh://127.0.0.1:2222', 'user@host')) {
    (Invoke-RemoteDryRun @('-Host', $good, '-DryRun')).Code -eq 0
  }
  @($refusals | Where-Object { -not $_ }).Count -eq 0 -and @($names | Where-Object { -not $_ }).Count -eq 0
}
# A preset name the file holds but that is not a plain name: only a CMakePresets.json of the case's own
# can hold one, so the script and the files it reads run from a copy in this test's scratch directory.
$presetTree = Join-Path $standIns 'preset-tree'
New-Item -ItemType Directory -Force -Path (Join-Path $presetTree 'tools'), (Join-Path $presetTree 'cmake') | Out-Null
Copy-Item -LiteralPath $remoteScript -Destination (Join-Path $presetTree 'tools')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'lib') -Destination (Join-Path $presetTree 'tools') -Recurse
Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../cmake/EngineShaderCosts.cmake') -Destination (Join-Path $presetTree 'cmake')
Set-Content -LiteralPath (Join-Path $presetTree 'CMakePresets.json') -Encoding ascii -Value '{"configurePresets":[{"name":"linux-server"},{"name":"linux-x$(id)"},{"name":"linux-a;b"}]}'
Test-That 'T303: a preset CMakePresets.json names that is not a plain name is refused; one that is runs' {
  $remoteScript = Join-Path $presetTree 'tools/remote-build.ps1'
  $plain = Invoke-RemoteDryRun @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'linux-server')
  $plain.Code -eq 0 -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'linux-x$(id)') '^remote-build: -Preset is a plain name: ') -and
    (Test-RemoteRefusal @('-Host', 'no-such-host.invalid', '-DryRun', '-Preset', 'linux-a;b') '^remote-build: -Preset is a plain name: ')
}
Test-That 'T303: every refusal comes before the first top-level call that reaches, syncs, prunes or sends, and the script pins how ssh gets its argument' {
  # Read off the script's syntax tree, since a case never runs remote-build.ps1 without -DryRun. A call
  # is a command in the script's own body; a call inside a function's body (Invoke-Remote inside
  # Invoke-SyncTree) runs only when that function is called, so it is not one, and a function's
  # definition is not a command at all.
  $tokens = $null; $errors = $null
  $ast = [System.Management.Automation.Language.Parser]::ParseFile($remoteScript, [ref]$tokens, [ref]$errors)
  $top = @($ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] }, $true) | Where-Object {
      $p = $_.Parent; $inFunction = $false
      while ($p) { if ($p -is [System.Management.Automation.Language.FunctionDefinitionAst]) { $inFunction = $true; break }; $p = $p.Parent }
      -not $inFunction })
  $offsets = { param($name) @($top | Where-Object { $_.GetCommandName() -ceq $name } | ForEach-Object { $_.Extent.StartOffset }) }
  $stops = & $offsets 'Stop-WithLine'
  $said = @($top | Where-Object { $_.GetCommandName() -ceq 'Stop-WithLine' } | ForEach-Object { "$($_.CommandElements[1].Extent.Text)" })
  $every = @('-Preset is a plain name', '-Preset is a Linux preset', '-Repeat is how many', '-Filter is a -Test option', '-Repeat is a -Test option',
             '-Filter holds a NUL', '-Host is an ssh alias')
  $lastStop = ($stops | Measure-Object -Maximum).Maximum
  $firsts = foreach ($name in @('Test-Reachable', 'Invoke-RemotePrune', 'Invoke-SyncTree', 'Invoke-Remote')) { $o = & $offsets $name; if ($o.Count) { ($o | Measure-Object -Minimum).Minimum } else { -1 } }
  $text = [IO.File]::ReadAllText($remoteScript)
  $errors.Count -eq 0 -and $stops.Count -eq $every.Count -and @($every | Where-Object { $e = $_; -not @($said | Where-Object { $_.Contains($e) }).Count }).Count -eq 0 -and
    $lastStop -gt 0 -and @($firsts | Where-Object { $_ -le $lastStop }).Count -eq 0 -and
    @([regex]::Matches($text, '(?m)^\s*\$PSNativeCommandArgumentPassing\s*=')).Count -eq 1 -and $text -cmatch '(?m)^\$PSNativeCommandArgumentPassing = ''Standard''\r?$' -and
    $text -cmatch '(?m)^\$PSNativeCommandUseErrorActionPreference = \$false\r?$' -and $text -notmatch '-R ''\$Filter'''
}
Remove-Item -Recurse -Force $standIns -ErrorAction SilentlyContinue

# --- the formatter's pin: tools/dev.ps1 format (tools/lib/Format.psm1) -----------------------------------
#
# Here beside the compiler cache's Windows half, for the same reason: the one CTest test these
# scripts' rules already have.

Import-Module (Join-Path $PSScriptRoot 'lib/Format.psm1') -Force
$fmtMajor = Get-ClangFormatMajor
Test-That 'format takes the pinned major, whatever its minor and its vendor line' {
  (Get-ClangFormatVerdict "clang-format version $fmtMajor.1.3 (https://github.com/llvm/llvm-project e9846648)").Ok -and
    (Get-ClangFormatVerdict "Ubuntu clang-format version $fmtMajor.0.0 (1ubuntu1)").Ok
}
Test-That 'and refuses another major in one line naming both and what to install' {
  $v = Get-ClangFormatVerdict 'clang-format version 19.1.5' -Path 'C:\x\clang-format.exe'
  -not $v.Ok -and $v.Major -eq 19 -and @($v.Message -split "`n").Count -eq 1 -and $v.Message -match '^format: ' -and
    $v.Message -match '19\.1\.5' -and $v.Message -match "formatted with $fmtMajor" -and $v.Message -match "LLVM $fmtMajor"
}
Test-That 'and a version line it cannot read' { -not (Get-ClangFormatVerdict 'nothing here').Ok -and -not (Get-ClangFormatVerdict '').Ok }

# --- the script's own refusals, before docker is asked anything ---------------------------------------

function Invoke-Script([string[]]$arguments, [hashtable]$environment = @{}) {
  $saved = @{}
  foreach ($k in $environment.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $environment[$k]) }
  try { $r = Invoke-TestScript $buildScript @arguments }
  finally { foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) } }
  return [pscustomobject]@{ Code = $r.Code; Lines = @($r.AllLines | Where-Object { $_.Trim() }) }
}
function Test-OneLine($r) {
  # One line, no PowerShell error record: no "At ...:line", no "Line |", no CategoryInfo, no stack.
  $r.Code -ne 0 -and $r.Lines.Count -eq 1 -and $r.Lines[0] -match '^linux-build: ' -and
    -not ($r.Lines -match 'ScriptStackTrace|CategoryInfo|Line \||At .*:\d+ char:')
}

$noDaemon = @{ DOCKER_HOST = 'tcp://127.0.0.1:9'; DOCKER_CONTEXT = $null }
Test-That '-Stale without -Prune: one line, exit 1' { Test-OneLine (Invoke-Script @('-Stale') $noDaemon) }
Test-That '-WhatIf on a build: one line, exit 1' { Test-OneLine (Invoke-Script @('-Preset', 'linux-clang-debug', '-WhatIf') $noDaemon) }
Test-That 'docker unreachable: one line, exit 1, no stack trace' {
  # A port nobody listens on, so the CLI fails at once; or, where docker is not installed (the
  # Linux CI container), the not-on-PATH line. Either is one line.
  $r = Invoke-Script @('-Prune', '-Stale', '-WhatIf') @{ DOCKER_HOST = 'tcp://127.0.0.1:9'; DOCKER_CONTEXT = $null }
  (Test-OneLine $r) -and $r.Lines[0] -match 'docker'
}
# What the script splices into the container's line is held before docker is asked anything
# (roadmap T299). Each refusal is one line, exit 1, naming the parameter and not docker, and every run
# has DOCKER_HOST at a port nobody listens on: a refusal that regressed then fails on the daemon's
# line here (or on the not-on-PATH line in the Linux container), and never reaches a daemon, takes the
# build lock, or lets git write anything.
function Test-Refusal([string[]]$arguments, [string]$names) {
  $r = Invoke-Script $arguments @{ DOCKER_HOST = 'tcp://127.0.0.1:9'; DOCKER_CONTEXT = $null }
  (Test-OneLine $r) -and $r.Lines[0] -cmatch $names -and $r.Lines[0] -notmatch 'docker'
}
Test-That 'T299: a preset that is not a Linux preset of CMakePresets.json: one line, exit 1' {
  (Test-Refusal @('-Preset', 'linux-nope', '-Test') '^linux-build: -Preset is .*linux-clang-debug') -and
    (Test-Refusal @('-Preset', 'msvc-debug') '^linux-build: -Preset is ') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug x') '^linux-build: -Preset is ')
}
Test-That 'T299: -Jobs and -Repeat that are not positive integers: one line, exit 1' {
  (Test-Refusal @('-Preset', 'linux-clang-debug', '-Jobs', '0') '^linux-build: -Jobs is ') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Jobs', '2.5') '^linux-build: -Jobs is ') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Test', '-Repeat', '0') '^linux-build: -Repeat is how many') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Test', '-Repeat', 'x') '^linux-build: -Repeat is how many') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Test', '-Repeat', '-3') '^linux-build: -Repeat is how many')
}
Test-That 'T299: -Filter or -Repeat without -Test, and a -Base that begins with a dash: one line, exit 1' {
  (Test-Refusal @('-Preset', 'linux-clang-debug', '-Filter', 'tools') '^linux-build: -Filter is a -Test option') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Repeat', '3') '^linux-build: -Repeat is a -Test option') -and
    (Test-Refusal @('-Docs', '-Base', '--output=x') '^linux-build: -Base is ')
}
Test-That 'T524: -Case without -Test, blank, and holding a control character: one line, exit 1' {
  (Test-Refusal @('-Preset', 'linux-clang-debug', '-Case', 'FlatMap*') '^linux-build: -Case is a -Test option') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Test', '-Case', ' ') '^linux-build: -Case is .*it is empty') -and
    (Test-Refusal @('-Preset', 'linux-clang-debug', '-Test', '-Case', "a`tb") '^linux-build: -Case holds a control character')
}

Test-That 'no child was lost after the last check above' { $true }

# --- report ---------------------------------------------------------------------------------------------

if (Get-PSCallStack | Where-Object { $_.Command -eq 'Invoke-Pester' }) {
  Describe 'tools/linux-build.ps1 -Prune and its volume sweep' {
    foreach ($r in $results) {
      It $r.What -TestCases @(@{ Ok = $r.Ok; Detail = $r.Detail }) {
        param($Ok, $Detail)
        if (-not $Ok) { throw "check failed$(if ($Detail) { ": $Detail" })" }
      }
    }
  }
  return
}

$failed = @($results | Where-Object { -not $_.Ok })
foreach ($r in $results) {
  if ($r.Ok) { Write-Host "  ok   $($r.What)" }
  else {
    Write-Host "  FAIL $($r.What)$(if ($r.Detail) { " (threw: $($r.Detail))" })" -ForegroundColor Red
    $r.Child | ForEach-Object { Write-Host "       $_" }
  }
}
Write-Host ''
if ($failed.Count -gt 0) {
  Write-Host "$($failed.Count) of $($results.Count) checks FAILED" -ForegroundColor Red
  exit 1
}
Write-Host "all $($results.Count) checks passed"
exit 0
