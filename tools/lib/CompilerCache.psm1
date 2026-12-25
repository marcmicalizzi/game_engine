# The Windows half of the shared compiler cache (roadmap T67): whether `tools/dev.ps1 configure` puts
# ccache in front of MSVC for this checkout, and what it then gives CMake. The Linux half lives in the
# containers (tools/lib/LinuxVolumes.psm1, Get-PresetScript). docs/ci/local-linux.md, "The compiler
# cache", is the long form, with the measurements and the caveat below.
#
# The decision is a pure function of facts the script gathers — what kind of checkout this is, what
# ENGINE_CCACHE says, which ccache is on PATH — so tools/linux-build.Tests.ps1 drives every rule
# without a compiler, a ccache or a build tree.
#
# **The caveat that decides where it is on.** ccache serves an object compiled in another checkout
# when the compile is the same, and on Windows that needs two settings that change what the object
# says about where it came from: base_dir, so the per-worktree absolute paths are rewritten relative
# to the build directory before they are hashed and before the compiler sees them; and
# hash_dir=false, so the build directory's own absolute path (which /Z7 debug information records)
# is not hashed either. An object served from the cache therefore carries, in its debug information,
# the build directory of the checkout that compiled it first, and its __FILE__ strings are relative
# ("..\..\core\base\src\assert.cpp") rather than absolute for the compiled source, while a header's
# stays absolute and names that first checkout (T315). A debugger opened on such a build can show
# another worktree's paths. So the launcher is **on by default only where nobody debugs**: in an
# agent's worktree (a root under .claude\worktrees\) and in the merge gate's (branch `gate`). In the
# owner's primary checkout, and in any other worktree, it is off unless ENGINE_CCACHE=1, so the
# owner's own debugging never meets an agent's paths. ENGINE_CCACHE=0 turns it off everywhere.

Set-StrictMode -Version Latest

# **4.13**, the first release that calls caching cl.exe supported rather than experimental. What the
# tree's MSVC compiles need, and the release each arrived in (ccache's release notes): caching MSVC at
# all (4.6), per-invocation settings on the command line (`ccache key=value cl ...`, 4.8: the launcher
# carries every setting, so a build run from an IDE or straight through ninja caches exactly as
# dev.ps1's does), /Z7 taken as overriding an earlier /Z option (4.8), /Fd left out of the hash (4.9;
# CMake's Ninja generator passes a compile PDB name even with /Z7), the absolute paths in MSVC's
# diagnostics rewritten relative under base_dir like the rest (4.11), the INCLUDE and EXTERNAL_INCLUDE variables in the hash
# (4.12: a different Visual Studio or SDK is a miss, not a wrong hit), and cl.exe supported (4.13).
# /showIncludes, which Ninja's `deps = msvc` reads for header dependencies, is stored with each result
# with its paths under base_dir made relative, so a hit replays the include list of *this* checkout's
# headers and Ninja's dependency log stays this checkout's. /Zc:preprocessor, /utf-8, /permissive-
# and the rest of cmake/EngineWarnings.cmake are ordinary options to it. The engine's own code uses no
# precompiled headers, but SDL3 and Jolt do (/Yc, /Yu), so a configure with the cache on switches
# them off (Get-CcacheConfigureArgs); and nothing scans for C++ modules (CMAKE_CXX_SCAN_FOR_MODULES is
# off), so there is no /sourceDependencies either.
$script:MinimumVersion = [version]'4.13'

# The same rule as the containers' 30 GB (docs/ci/local-linux.md, "The compiler cache", for the
# measured object sizes it comes from).
$script:MaxSize = '30G'

function Get-CheckoutKind {
  <#
  .SYNOPSIS
    `primary` for the repository's main checkout (its git directory is the common one), `agent` for a
    worktree under .claude\worktrees\, `gate` for the merge gate's worktree (branch `gate`), and
    `worktree` for any other linked worktree.
  #>
  param(
    [Parameter(Mandatory)][string]$Root,
    [Parameter(Mandatory)][string]$GitDir,
    [Parameter(Mandatory)][string]$CommonDir,
    [string]$Branch
  )
  $key = { param($p) ($p -replace '\\', '/').TrimEnd('/').ToLowerInvariant() }
  if ((& $key $GitDir) -eq (& $key $CommonDir)) { return 'primary' }
  if ($Root -match '[\\/]\.claude[\\/]worktrees[\\/]') { return 'agent' }
  if ($Branch -eq 'gate') { return 'gate' }
  return 'worktree'
}

function ConvertFrom-CcacheVersion([string]$Text) {
  # `ccache --version`'s first line: "ccache version 4.13.1". $null for anything else.
  if ("$Text" -match 'ccache version (\d+\.\d+(?:\.\d+)?)') { return [version]$Matches[1] }
  return $null
}

function Find-Ccache {
  <#
  .SYNOPSIS
    The ccache this configure uses: the one on PATH, or else the one `winget install ccache` put in
    %LOCALAPPDATA%\Microsoft\WinGet\Links. $null when neither has one; else Path and Where ('PATH'
    or 'WinGet Links', for the line dev.ps1 prints).
  .DESCRIPTION
    winget adds its Links directory to the user's PATH, but only processes started after the
    install see it: a shell (an agent harness's, an IDE's) started before then has no ccache on PATH
    while one sits in Links, and every configure it ran printed `ccache: off` in a worktree that
    should have had it on (batch 33). So Links is looked in too, by its known place rather than by
    reading the registry's PATH, and dev.ps1 then runs `ccache --version` from the path found here.
  .PARAMETER OnPath
    What `Get-Command ccache` resolved, or empty.
  .PARAMETER Exists
    How a file is tested for, so the rule is testable without a ccache (a scriptblock over a path).
  #>
  param(
    [AllowEmptyString()][string]$OnPath,
    [AllowEmptyString()][string]$LocalAppData,
    [scriptblock]$Exists = { param($p) Test-Path -LiteralPath $p -PathType Leaf }
  )
  if ($OnPath) { return [pscustomobject]@{ Path = $OnPath; Where = 'PATH' } }
  if (-not $LocalAppData) { return $null }
  $sep = if ($LocalAppData.Contains('/') -and -not $LocalAppData.Contains('\')) { '/' } else { '\' }
  $links = $LocalAppData.TrimEnd('\', '/') + "${sep}Microsoft${sep}WinGet${sep}Links${sep}ccache.exe"
  if (& $Exists $links) { return [pscustomobject]@{ Path = $links; Where = 'WinGet Links' } }
  return $null
}

function Get-CcachePlan {
  <#
  .SYNOPSIS
    Whether this configure puts ccache in front of the compiler, why, and with what. Enabled, Reason
    (a phrase for the one line dev.ps1 prints), and when enabled: Exe, Version, BaseDir, CacheDir,
    MaxSize, Launcher (the CMake list for CMAKE_<LANG>_COMPILER_LAUNCHER).
  .PARAMETER MainRoot
    The repository's main checkout. base_dir is its parent, which holds it, its .claude\worktrees\
    and the gate's worktree beside it (the workspace folder, for game_engine and ge-gate beside
    it); the cache is <MainRoot>_local\ccache beside it, where the owner's other
    machine-local files already live, unless CacheDir names another.
  #>
  param(
    [Parameter(Mandatory)][ValidateSet('primary', 'agent', 'gate', 'worktree')][string]$Kind,
    [AllowEmptyString()][string]$Setting,
    [AllowEmptyString()][string]$Exe,
    [AllowNull()][version]$Version,
    [Parameter(Mandatory)][string]$MainRoot,
    [AllowEmptyString()][string]$CacheDir,
    [bool]$IsWindows = $true
  )
  $off = { param($why) [pscustomobject]@{ Enabled = $false; Reason = $why } }
  if (-not $IsWindows) { return & $off 'Windows only: the Linux containers carry their own (tools/linux-build.ps1)' }
  if ($Setting -eq '0') { return & $off 'ENGINE_CCACHE=0' }
  # On by default where nobody debugs; elsewhere only when asked for.
  $wanted = ($Kind -in @('agent', 'gate')) -or ($Setting -eq '1')
  if (-not $wanted) {
    $what = if ($Kind -eq 'primary') { 'the primary checkout' } else { 'a worktree that is neither an agent''s nor the gate''s' }
    return & $off "$what (ENGINE_CCACHE=1 turns it on; a cached object's debug information names the checkout that compiled it first)"
  }
  if (-not $Exe) { return & $off 'ccache is not on PATH or in WinGet''s Links (winget install ccache)' }
  if (-not $Version -or $Version -lt $script:MinimumVersion) {
    return & $off "ccache $(if ($Version) { $Version } else { 'of an unknown version' }) is older than $script:MinimumVersion, the first that supports cl.exe"
  }
  # By string rather than Split-Path and Join-Path, so the rule reads the same on a machine whose
  # separator is the other one (tools.linux_build runs this module's tests in the containers too).
  $main = $MainRoot.TrimEnd('\', '/')
  $sep = if ($main.Contains('\')) { '\' } else { '/' }
  $base = $main -replace '[\\/][^\\/]+$', ''
  $leaf = $main -replace '^.*[\\/]', ''
  if (-not $CacheDir) { $CacheDir = "$base$sep${leaf}_local${sep}ccache" }
  $fwd = { param($p) $p -replace '\\', '/' }
  $launcher = @(
    (& $fwd $Exe),
    "base_dir=$(& $fwd $base)",
    "cache_dir=$(& $fwd $CacheDir)",
    'hash_dir=false',
    "max_size=$script:MaxSize"
  ) -join ';'
  return [pscustomobject]@{
    Enabled = $true; Reason = "$Kind checkout"; Exe = $Exe; Version = $Version; BaseDir = $base
    CacheDir = $CacheDir; MaxSize = $script:MaxSize; Launcher = $launcher
  }
}

function Get-CcacheConfigureArgs {
  <#
  .SYNOPSIS
    The cache variables a configure passes for a plan. Enabled: the launcher for C and C++; the
    debug information in the object (/Z7, CMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded) for the
    configurations that carry it, because ccache cannot cache /Zi — every /Zi compile writes into one
    shared PDB through mspdbsrv, which is a side effect no cache can replay; and no precompiled
    headers (CMAKE_DISABLE_PRECOMPILE_HEADERS), which the engine never uses but SDL3 and Jolt do,
    so that their sources cache like the rest (the containers found 749 compiles a run that could
    not, docs/ci/local-linux.md "The compiler cache"). Disabled: nothing at all,
    unless the build tree still carries a launcher an earlier configure of this script set
    (-CachedLauncher, read from CMakeCache.txt), which it then removes with the format, so a tree
    switched off is the tree it was before it was switched on.
  #>
  param([Parameter(Mandatory)][object]$Plan, [AllowEmptyString()][string]$CachedLauncher)
  if ($Plan.Enabled) {
    return @(
      "-DCMAKE_C_COMPILER_LAUNCHER=$($Plan.Launcher)",
      "-DCMAKE_CXX_COMPILER_LAUNCHER=$($Plan.Launcher)",
      '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>',
      '-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON'
    )
  }
  if (Test-OwnLauncher $CachedLauncher) {
    return @('-UCMAKE_C_COMPILER_LAUNCHER', '-UCMAKE_CXX_COMPILER_LAUNCHER', '-UCMAKE_MSVC_DEBUG_INFORMATION_FORMAT',
             '-UCMAKE_DISABLE_PRECOMPILE_HEADERS')
  }
  return @()
}

function Test-OwnLauncher([string]$Launcher) {
  # A launcher this module wrote: a ccache executable followed by its settings. Anything else — none,
  # or a launcher somebody set by hand (sccache, a ccache without settings) — is not this module's
  # to remove.
  return "$Launcher" -match '(^|[\\/])ccache(\.exe)?;(.*;)?cache_dir='
}

function Test-CcacheReconfigure {
  # Whether a configured tree has to be configured again before it builds: its launcher is not the
  # one the plan wants (turned on, turned off, or a different cache or ccache).
  param([Parameter(Mandatory)][object]$Plan, [AllowEmptyString()][string]$CachedLauncher)
  if ($Plan.Enabled) { return $CachedLauncher -ne $Plan.Launcher }
  return Test-OwnLauncher $CachedLauncher
}

function Read-CachedLauncher([string]$BuildDir) {
  # CMAKE_CXX_COMPILER_LAUNCHER as the build tree's CMakeCache.txt has it, or ''.
  $cache = Join-Path $BuildDir 'CMakeCache.txt'
  if (-not (Test-Path -LiteralPath $cache)) { return '' }
  $line = Select-String -LiteralPath $cache -Pattern '^CMAKE_CXX_COMPILER_LAUNCHER(:[A-Z]+)?=(.*)$' | Select-Object -First 1
  if ($line) { return $line.Matches[0].Groups[2].Value }
  return ''
}

# --- what the cache answered in one build (roadmap T401) ------------------------------------------
#
# The containers print the difference of ccache's counters across their build
# (tools/lib/LinuxVolumes.psm1, ccache_report), which is that build's own since one container builds
# at a time. On Windows several checkouts build at once into this one cache, so the same difference
# counts everybody's compiles. ccache keeps the results of single invocations too, in the file
# CCACHE_STATSLOG names; `tools/dev.ps1 build` names one in the build tree for the length of the
# build, and the line it prints is that file's counts in the containers' words, with the machine's
# counters before and after behind them (docs/ci/run-records.md).

function ConvertFrom-CcacheStatistics([string[]]$Lines) {
  # `ccache --print-stats` and `--print-log-stats`: a counter's name, a tab and its value a line.
  # A hashtable of them, or $null when no line is one (another format is not a row of zeros).
  $counters = @{}
  foreach ($line in @($Lines)) {
    if ("$line" -match '^([a-z_]+)\t(\d+)\s*$') { $counters[$Matches[1]] = [long]$Matches[2] }
  }
  if ($counters.Count -eq 0) { return $null }
  return $counters
}

function Get-CcacheStatistics {
  <#
  .SYNOPSIS
    The counters of a plan's cache (Get-CcachePlan's, enabled), or with -StatsLog the counts of the
    invocations that file recorded. $null when ccache gives none. A stats log that does not exist is
    a build in which ccache never ran: every count is zero.
  #>
  param([Parameter(Mandatory)][object]$Plan, [AllowEmptyString()][string]$StatsLog)
  if (-not $StatsLog) {
    $lines = @(& $Plan.Exe --dir $Plan.CacheDir --print-stats 2>$null)
    if ($LASTEXITCODE -ne 0) { return $null }
    return ConvertFrom-CcacheStatistics $lines
  }
  if (-not (Test-Path -LiteralPath $StatsLog)) { return @{ cache_miss = [long]0 } }
  $saved = $env:CCACHE_STATSLOG
  $env:CCACHE_STATSLOG = $StatsLog
  try {
    $lines = @(& $Plan.Exe --dir $Plan.CacheDir --print-log-stats 2>$null)
    if ($LASTEXITCODE -ne 0) { return $null }
  } finally { $env:CCACHE_STATSLOG = $saved }
  return ConvertFrom-CcacheStatistics $lines
}

function Measure-CcacheUse([hashtable]$Counters, [hashtable]$Since = @{}) {
  # Hits (Direct and Preprocessed), Compiled and NotCacheable between two readings, sorted as the
  # containers' ccache_report sorts them: what is neither a hit, a miss nor one of the bookkeeping
  # counters is a compile ccache would not cache. Both print options also give two of the cache's
  # settings, max_cache_size_kibibyte and max_files_in_cache. A difference of two readings cancels
  # them; a stats log's counts stand alone, and the size limit would read as millions of compiles.
  $use = [pscustomobject]@{ Direct = [long]0; Preprocessed = [long]0; Hits = [long]0; Compiled = [long]0; NotCacheable = [long]0 }
  foreach ($id in $Counters.Keys) {
    $n = [long]$Counters[$id]
    if ($Since.ContainsKey($id)) { $n -= [long]$Since[$id] }
    if ($id -eq 'direct_cache_hit') { $use.Direct = $n }
    elseif ($id -eq 'preprocessed_cache_hit') { $use.Preprocessed = $n }
    elseif ($id -eq 'cache_miss') { $use.Compiled = $n }
    elseif ($n -gt 0 -and $id -notmatch '^(direct_cache_miss|preprocessed_cache_miss|cache_size_kibibyte|files_in_cache|max_cache_size_kibibyte|max_files_in_cache|cleanups_performed|recache|stats_.*|local_storage_.*|remote_storage_.*)$') { $use.NotCacheable += $n }
  }
  $use.Hits = $use.Direct + $use.Preprocessed
  return $use
}

function Format-CcacheUse([object]$Use) {
  # The containers' line without its `ccache: `.
  $total = $Use.Hits + $Use.Compiled
  if ($total -eq 0 -and $Use.NotCacheable -eq 0) { return 'nothing was compiled' }
  $share = if ($total -gt 0) { 100.0 * $Use.Hits / $total } else { 0.0 }
  return ('{0} of {1} compiles from the cache ({2:F1}%: {3} direct, {4} preprocessed), {5} compiled, {6} not cacheable' -f
          $Use.Hits, $total, $share, $Use.Direct, $Use.Preprocessed, $Use.Compiled, $Use.NotCacheable)
}

function Format-CcacheReport {
  <#
  .SYNOPSIS
    The one line a build prints: this build's own counts (-Own), then the machine's counters -Before
    and -After it. Any of the three may be $null, not read, and the line then says so rather than
    printing a zero.
  #>
  param([AllowNull()][hashtable]$Own, [AllowNull()][hashtable]$Before, [AllowNull()][hashtable]$After)
  $machine = 'the machine''s counters were not read'
  $between = ''
  if ($null -ne $Before -and $null -ne $After) {
    $b = Measure-CcacheUse $Before
    $a = Measure-CcacheUse $After
    $machine = "the machine's counters $($b.Hits) hits, $($b.Compiled) misses before and $($a.Hits), $($a.Compiled) after"
    $between = "; every checkout's compiles between those: $(Format-CcacheUse (Measure-CcacheUse $After $Before))"
  }
  if ($null -eq $Own) { return "ccache: this build's own counts were not read; $machine$between" }
  return "ccache: $(Format-CcacheUse (Measure-CcacheUse $Own)); $machine"
}

# --- the shader compile cache (roadmap T76) -----------------------------------------------------
#
# slangc is not a compiler ccache wraps, so the shaders have a cache of their own
# (tools/shader_meter/src/shader_cache.h; docs/ci/what-to-run.md, "The shader cache"), switched by
# the same rules as ccache: on in an agent's worktree and the gate's, off in the primary checkout
# and any other worktree unless ENGINE_SHADER_CACHE=1, and ENGINE_SHADER_CACHE=0 off everywhere.
# The SPIR-V carries no path (one that would is compiled and never stored), so the caveat that keeps
# ccache out of the owner's checkout does not arise here; the rule is the same so the owner's
# checkout changes only when asked. It needs no ccache and no Windows: the store is a directory
# beside ccache's (<main checkout>_local\shader-cache, or $env:ENGINE_SHADER_CACHE_DIR), handed to
# CMake as ENGINE_SHADER_CACHE_DIR, so a build run straight through ninja uses it as dev.ps1's does.

function Get-ShaderCachePlan {
  <#
  .SYNOPSIS
    Whether this configure gives the build the shader compile cache, why, and where: Enabled,
    Reason, and when enabled Dir (forward slashes, as CMake is given it).
  #>
  param(
    [Parameter(Mandatory)][ValidateSet('primary', 'agent', 'gate', 'worktree')][string]$Kind,
    [AllowEmptyString()][string]$Setting,
    [Parameter(Mandatory)][string]$MainRoot,
    [AllowEmptyString()][string]$CacheDir
  )
  $off = { param($why) [pscustomobject]@{ Enabled = $false; Reason = $why } }
  if ($Setting -eq '0') { return & $off 'ENGINE_SHADER_CACHE=0' }
  $wanted = ($Kind -in @('agent', 'gate')) -or ($Setting -eq '1')
  if (-not $wanted) {
    $what = if ($Kind -eq 'primary') { 'the primary checkout' } else { 'a worktree that is neither an agent''s nor the gate''s' }
    return & $off "$what (ENGINE_SHADER_CACHE=1 turns it on)"
  }
  $main = $MainRoot.TrimEnd('\', '/')
  $sep = if ($main.Contains('\')) { '\' } else { '/' }
  $base = $main -replace '[\\/][^\\/]+$', ''
  $leaf = $main -replace '^.*[\\/]', ''
  if (-not $CacheDir) { $CacheDir = "$base$sep${leaf}_local${sep}shader-cache" }
  return [pscustomobject]@{ Enabled = $true; Reason = "$Kind checkout"; Dir = ($CacheDir -replace '\\', '/') }
}

function Get-ShaderCacheConfigureArgs {
  # The cache variable a configure passes: the store when enabled; when not, an empty value only if
  # the tree still names one (so a tree never switched on is configured exactly as before).
  param([Parameter(Mandatory)][object]$Plan, [AllowEmptyString()][string]$CachedDir)
  if ($Plan.Enabled) { return @("-DENGINE_SHADER_CACHE_DIR=$($Plan.Dir)") }
  if ($CachedDir) { return @('-DENGINE_SHADER_CACHE_DIR=') }
  return @()
}

function Test-ShaderCacheReconfigure {
  # Whether a configured tree's store is not the one the plan wants (switched on, off, or moved).
  param([Parameter(Mandatory)][object]$Plan, [AllowEmptyString()][string]$CachedDir)
  if ($Plan.Enabled) { return $CachedDir -ne $Plan.Dir }
  return [bool]$CachedDir
}

function Read-CachedShaderCacheDir([string]$BuildDir) {
  # ENGINE_SHADER_CACHE_DIR as the build tree's CMakeCache.txt has it, or ''.
  $cache = Join-Path $BuildDir 'CMakeCache.txt'
  if (-not (Test-Path -LiteralPath $cache)) { return '' }
  $line = Select-String -LiteralPath $cache -Pattern '^ENGINE_SHADER_CACHE_DIR(:[A-Z]+)?=(.*)$' | Select-Object -First 1
  if ($line) { return $line.Matches[0].Groups[2].Value }
  return ''
}

# --- a corrupt object at the link (LNK1236) ------------------------------------------------------
#
# MSVC's linker sometimes refuses an object this machine built a moment before: "fatal error
# LNK1236: corrupt or invalid COFF sections", four times on 2026-11-14 (docs/ci/local-linux.md,
# "A corrupt object at the link"). `tools/dev.ps1 build` recognises the line in the build's output,
# removes the object and the library holding it, rebuilds that one target with CCACHE_RECACHE=1
# (so that a cache entry with bad bytes would be replaced; none has been found), and runs the build
# once more. Every object kept so far was whole (docs/experiments/link-refusals.md). These are the
# pure parts, tested on canned logs in tools/linux-build.Tests.ps1.

# Every LNK1236 line of a build's output: Library (the archive as the linker named it, or $null),
# Member (the object inside it), Object (an object linked directly, or $null) and Named (what the
# line said). One per distinct object.
function Find-CorruptObjectError([string[]]$Lines) {
  $found = [ordered]@{}
  foreach ($line in @($Lines)) {
    if ("$line" -notmatch '^\s*(?<where>\S.*?)\s*:\s*fatal error (?<code>LNK1236|LNK1107)\b') { continue }
    $where = $Matches['where'].Trim('"')
    $code = $Matches['code']
    if ($where -match '^LINK$' -or $found.Contains($where)) { continue }
    if ($where -match '^(?<lib>.+?\.lib)\((?<member>[^()]+)\)$') {
      $found[$where] = [pscustomobject]@{ Code = $code; Library = $Matches['lib']; Member = $Matches['member']; Object = $null; Named = $where }
    } elseif ($where -match '\.lib$') {
      # LNK1107 names the archive itself ("invalid or corrupt file: cannot read at 0x..."): the
      # library is what is short, not one object in it.
      $found[$where] = [pscustomobject]@{ Code = $code; Library = $where; Member = $null; Object = $null; Named = $where }
    } else {
      $found[$where] = [pscustomobject]@{ Code = $code; Library = $null; Member = $null; Object = $where; Named = $where }
    }
  }
  return @($found.Values)
}

# The explicit inputs `ninja -t query <target>` lists for one target, in the order it lists them
# (the `| implicit` and `|| order-only` ones left out: they are not what the archive holds).
function ConvertFrom-NinjaQueryInput([string[]]$Lines) {
  $inputs = New-Object System.Collections.Generic.List[string]
  $in = $false
  foreach ($line in @($Lines)) {
    $l = "$line".TrimEnd()
    if ($l -match '^  input: ') { $in = $true; continue }
    if ($l -match '^  \S') { $in = $false; continue }
    if (-not $in -or $l -notmatch '^    (\S.*)$') { continue }
    $item = $Matches[1]
    if ($item.StartsWith('|')) { continue }
    $inputs.Add($item)
  }
  return $inputs.ToArray()
}

function Get-PathLeaf([string]$path) { return ($path -split '[\\/]')[-1] }

# The build-tree path of a library the linker named by its file name alone: the token of a link
# command in the same output that ends in that name (`/WHOLEARCHIVE:schemas\x.lib` included), or
# the input of the top-level phony alias CMake writes for it, through -Query; $null if neither.
function Resolve-LinkedLibrary([string[]]$Lines, [string]$Library, [scriptblock]$Query) {
  if ($Library -match '[\\/]') { return $Library }
  foreach ($line in @($Lines)) {
    if ("$line" -notmatch [regex]::Escape($Library)) { continue }
    foreach ($token in ("$line" -split '\s+')) {
      $t = ($token.Trim('"') -replace '^[/-]WHOLEARCHIVE:', '').Trim('"')
      if ($t -match '[\\/]' -and (Get-PathLeaf $t) -ieq $Library) { return $t }
    }
  }
  if ($Query) {
    $inputs = @(ConvertFrom-NinjaQueryInput @(& $Query $Library))
    $alias = @($inputs | Where-Object { (Get-PathLeaf $_) -ieq $Library })
    if ($alias.Count -gt 0) { return $alias[0] }
  }
  return $null
}

<#
.SYNOPSIS
  What `tools/dev.ps1 build` does about the LNK1236 lines of a failed build's output: one repair per
  corrupt object, with Named (as the linker said it), Library (its build-tree path, or $null),
  Objects (the build-tree paths to remove: every input of that library with the member's file name,
  or the object itself) and Target (what to rebuild: the library, or the object). Remove is the
  library and the objects. An object the build graph does not show comes back with no Objects and
  is not repaired. -Query runs `ninja -t query` on a target and returns its lines.
#>
function Get-CorruptObjectRepair {
  param([string[]]$Lines, [scriptblock]$Query)
  $repairs = New-Object System.Collections.Generic.List[object]
  foreach ($e in (Find-CorruptObjectError $Lines)) {
    if ($e.Object) {
      $repairs.Add([pscustomobject]@{ Code = $e.Code; Named = $e.Named; Library = $null; Objects = @($e.Object); Target = $e.Object; Remove = @($e.Object) })
      continue
    }
    $lib = Resolve-LinkedLibrary $Lines $e.Library $Query
    if (-not $e.Member) {   # the library itself (LNK1107): archived again from its objects
      [string[]]$own = @()
      if ($lib) { $own = @($lib) }
      $repairs.Add([pscustomobject]@{ Code = $e.Code; Named = $e.Named; Library = $lib; Objects = @(); Target = $lib; Remove = $own })
      continue
    }
    $objects = @()
    if ($lib -and $Query) {
      $leaf = Get-PathLeaf $e.Member
      $objects = @(ConvertFrom-NinjaQueryInput @(& $Query $lib) | Where-Object { (Get-PathLeaf $_) -ieq $leaf })
    }
    [string[]]$remove = @()
    if ($objects.Count -gt 0) { $remove = @($objects) + @($lib) }
    $repairs.Add([pscustomobject]@{ Code = $e.Code; Named = $e.Named; Library = $lib; Objects = $objects; Target = $lib; Remove = $remove })
  }
  return $repairs.ToArray()
}

# --- the image being linked refused (LNK1136; roadmap T473) ----------------------------------------
#
# On 2026-12-24 a release build stopped twice on "fatal error LNK1136: invalid or corrupt file" that
# named the bench being linked: the linker's own earlier output, which an incremental link reads. No
# object and no library is at fault, so neither repair above is wanted: the next link has to start
# from nothing.

# The images of a build's output that were refused with LNK1136 by their own link, spelt with `/`,
# each once. A line that names anything but the image its step was linking (a library, an object, an
# archive being written) is not one: moving the image aside would mend none of those.
function Find-CorruptImage([string[]]$Lines) {
  $found = [ordered]@{}
  $linking = $null
  foreach ($line in @($Lines)) {
    $text = "$line"
    if ($text -match '^\[\d+/\d+\] ') {   # ninja prints a step's line before what the step printed
      $linking = if ($text -match '^\S+ Linking (?:C|CXX) (?:executable|shared library|shared module) (\S+)') { ConvertTo-NinjaPath $Matches[1] }
      continue
    }
    if ($text -notmatch '^\s*(?<where>\S.*?)\s*:\s*fatal error LNK1136\b') { continue }
    $where = ConvertTo-NinjaPath $Matches['where']
    if ($where -ieq $linking) { $found[$where] = $true }
  }
  return @($found.Keys)
}

<#
.SYNOPSIS
  What `tools/dev.ps1 build` does about the images Find-CorruptImage finds in -Built (Code, Lines):
  each is moved from -BuildDir to -KeptDir with its .ilk, and -Build runs the build once more.
.DESCRIPTION
  With both files gone the linker reads nothing of its own and links whole. The refused link itself
  may have removed them, as it had both times it was seen, so a file that is not there is said and is
  no error. Returns the second build's Code and Lines, and in Again the images that one was refused:
  there is no third.
#>
function Repair-CorruptImage {
  param([Parameter(Mandatory)][object]$Built, [Parameter(Mandatory)][string]$BuildDir,
        [Parameter(Mandatory)][string]$KeptDir, [Parameter(Mandatory)][scriptblock]$Build)
  foreach ($image in (Find-CorruptImage $Built.Lines)) {
    $files = foreach ($file in @($image, [System.IO.Path]::ChangeExtension($image, '.ilk'))) {
      $from = Join-Path $BuildDir $file
      if (-not (Test-Path -LiteralPath $from -PathType Leaf)) { "$file was already gone"; continue }
      $to = Join-Path $KeptDir $file
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
      Move-Item -LiteralPath $from -Destination $to -Force
      "moved $file ($((Get-Item -LiteralPath $to).Length) B) to $KeptDir"
    }
    Write-Host "build: LNK1136 in $image, the image being linked: $($files -join ', '); linking it once more from nothing" -ForegroundColor Yellow
  }
  $second = & $Build
  return [pscustomobject]@{ Code = $second.Code; Lines = @($second.Lines); Again = @(Find-CorruptImage $second.Lines) }
}

# --- what a repair found, and a second refusal (roadmap T377) --------------------------------------
#
# The forty kept objects read on 2026-12-22 were all whole, so a repair now says what it found
# instead of leaving it to be read later, and a link that refuses again an object another link has
# just taken is tried once more alone. Pure over a build's lines and over streams, so the tests
# need no compiler and no build tree.

# One spelling for a build-tree path: ninja's status lines have `\`, its FAILED lines and queries `/`.
function ConvertTo-NinjaPath([string]$Path) { return $Path.Trim('"').Replace('\', '/') }

# What `ninja -t query <target>` lists under `outputs:`, which is every target that uses this one.
function ConvertFrom-NinjaQueryOutput([string[]]$Lines) {
  $users = New-Object System.Collections.Generic.List[string]
  $in = $false
  foreach ($line in @($Lines)) {
    $text = "$line".TrimEnd()
    if ($text -match '^  outputs:') { $in = $true; continue }
    if ($text -match '^(  )?\S') { $in = $false; continue }
    if ($in -and $text -match '^    (\S.*)$') { $users.Add($Matches[1]) }
  }
  return $users.ToArray()
}

<#
.SYNOPSIS
  A build's links, read from its output, every path spelt with `/`: Linked (those that succeeded),
  Failed (every output of a FAILED line, a compile's too), Refused (Output, Named, Library, Object:
  one per link and refused object) and Beside (the links that finished after the first failure).
  Ninja prints a step when it ends and starts none after a failure, so Beside is what was running
  when the first link failed, a later refusal included.
#>
function Get-LinkResult([string[]]$Lines) {
  $linked = [ordered]@{}
  $failed = [ordered]@{}
  $beside = [ordered]@{}
  $refused = New-Object System.Collections.Generic.List[object]
  $output = $null
  foreach ($line in @($Lines)) {
    $text = "$line"
    if ($text -match '^\[\d+/\d+\] Linking (?:C|CXX) (?:executable|shared library|shared module) (\S+)') {
      $path = ConvertTo-NinjaPath $Matches[1]
      $linked[$path] = $true
      if ($null -ne $output) { $beside[$path] = $true }
      continue
    }
    if ($text -match '^FAILED:\s+(?:\[code=-?\d+\]\s+)?(\S+)') {
      $output = ConvertTo-NinjaPath $Matches[1]
      $failed[$output] = $true
      if ($linked.Contains($output)) { $linked.Remove($output) }
      continue
    }
    if ($null -eq $output) { continue }
    foreach ($e in @(Find-CorruptObjectError @($text))) {
      $refused.Add([pscustomobject]@{ Output = $output; Named = $e.Named; Library = $e.Library; Object = $e.Object })
    }
  }
  return [pscustomobject]@{ Linked = @($linked.Keys); Failed = @($failed.Keys); Refused = $refused.ToArray(); Beside = @($beside.Keys) }
}

<#
.SYNOPSIS
  Whether a build that was refused again after its repair is tried once more: Targets (the refused
  outputs, to be linked alone, or none), Elsewhere (the links that took the same object) and Reason.
.DESCRIPTION
  Only when every failure is such a refusal and every refused object has just linked elsewhere: into
  another output of -Lines, the refused build, or of -Earlier, the build before the repair, unless
  the repair archived or compiled that file since (-Rebuilt, its targets). A bad object is refused
  by whoever links it, and fails the build as before.
#>
function Get-LoneLinkRetry {
  param([string[]]$Lines, [string[]]$Earlier, [string[]]$Rebuilt, [scriptblock]$Query)
  $no = { param($why) [pscustomobject]@{ Targets = @(); Elsewhere = @(); Reason = $why } }
  $now = Get-LinkResult $Lines
  $outputs = @($now.Refused | ForEach-Object { $_.Output } | Select-Object -Unique)
  if ($outputs.Count -eq 0) { return & $no 'no link was refused an object' }
  $other = @($now.Failed | Where-Object { $_ -notin $outputs })
  if ($other.Count -gt 0) { return & $no "$($other[0]) failed for another reason" }
  $before = @((Get-LinkResult $Earlier).Linked)
  $renewed = @($Rebuilt | Where-Object { $_ } | ForEach-Object { ConvertTo-NinjaPath $_ })
  $elsewhere = [ordered]@{}
  foreach ($refusal in $now.Refused) {
    $file = if ($refusal.Library) { Resolve-LinkedLibrary $Lines $refusal.Library $Query } else { $refusal.Object }
    if (-not $file) { return & $no "the build graph does not show $($refusal.Named)" }
    $users = @(ConvertFrom-NinjaQueryOutput @(& $Query $file) | ForEach-Object { ConvertTo-NinjaPath $_ })
    $since = @($now.Linked)
    if ((ConvertTo-NinjaPath $file) -notin $renewed) { $since += $before }
    $took = @($since | Where-Object { $_ -in $users -and $_ -notin $outputs })
    if ($took.Count -eq 0) { return & $no "no other link has taken $($refusal.Named) since it was built" }
    foreach ($path in $took) { $elsewhere[$path] = $true }
  }
  return [pscustomobject]@{ Targets = $outputs; Elsewhere = @($elsewhere.Keys); Reason = 'the same object has just linked elsewhere' }
}

# Whether a link command is a whole link, from what `ninja -t commands -s <image>` prints: $true when
# the last incremental switch on its last line is `/INCREMENTAL:NO` (the linker takes the last), $false
# when it is another, $null when the line has none. The linker's own default is not guessed.
function Test-WholeLink([string[]]$Lines) {
  $command = "$(@($Lines | Where-Object { "$_".Trim() }) | Select-Object -Last 1)"
  $switches = [regex]::Matches($command, '(?i)(?<=^|[\s"])[/-]INCREMENTAL(:\w+)?(?=$|[\s"])')
  if ($switches.Count -eq 0) { return $null }
  return $switches[$switches.Count - 1].Groups[1].Value -ieq ':NO'
}

# Whether an image had linked before the build that began at -Since, from the creation times of its
# PDB (-Symbols) and its .ilk (-State), $null for a file that is not there: $true when either is older
# than the build, $false when the PDB is there and is not, $null when neither can say, since what a
# refused link does to these files is not known.
function Test-LinkedBefore([Nullable[DateTime]]$Symbols, [Nullable[DateTime]]$State, [DateTime]$Since) {
  if ($null -ne $Symbols -and $Symbols -lt $Since) { return $true }
  if ($null -ne $State -and $State -lt $Since) { return $true }
  if ($null -ne $Symbols) { return $false }
  return $null
}

# Up to -Count bytes of a stream from an offset: fewer only where the stream ends.
function Read-StreamBytes([System.IO.Stream]$Stream, [long]$Offset, [int]$Count) {
  $bytes = [byte[]]::new($Count)
  $have = 0
  [void]$Stream.Seek($Offset, [System.IO.SeekOrigin]::Begin)
  while ($have -lt $Count) {
    $got = $Stream.Read($bytes, $have, $Count - $have)
    if ($got -le 0) { break }
    $have += $got
  }
  if ($have -eq $Count) { return , $bytes }
  $short = [byte[]]::new($have)
  [Array]::Copy($bytes, $short, $have)
  return , $short
}

<#
.SYNOPSIS
  A COFF object's header and section table as the linker finds them: Size, Sections, BigObject (the
  /bigobj header), Stamp (the time stamp's word) and StampAt (its offset), and Problem, the first
  table or section that does not fit the file, or ''. The object may lie inside an archive (-Offset,
  -Size). It is what tells a short or half-written object from a whole one, not a full validation.
#>
function Read-CoffFacts([System.IO.Stream]$Stream, [long]$Offset = 0, [long]$Size = -1) {
  if ($Size -lt 0) { $Size = $Stream.Length - $Offset }
  $facts = [pscustomobject]@{ Size = $Size; Sections = 0L; BigObject = $false; Stamp = [uint32]0; StampAt = 4; Problem = '' }
  # A library cut short inside this member: its stated size is there and its bytes are not.
  if ($Offset + $Size -gt $Stream.Length) { $facts.Problem = 'its member runs past the library''s end'; return $facts }
  $head = Read-StreamBytes $Stream $Offset ([int][Math]::Min(56, [Math]::Max(0, $Size)))
  $big = $head.Length -ge 4 -and [BitConverter]::ToUInt16($head, 0) -eq 0 -and [BitConverter]::ToUInt16($head, 2) -eq 0xffff
  if ($head.Length -lt $(if ($big) { 56 } else { 20 })) { $facts.Problem = 'shorter than a COFF header'; return $facts }
  if ($big) {
    $facts.BigObject = $true
    $facts.StampAt = 8
    $facts.Sections = [long][BitConverter]::ToUInt32($head, 44)
    $symbols = [long][BitConverter]::ToUInt32($head, 48)
    $symbolBytes = 20L * [BitConverter]::ToUInt32($head, 52)
    $table = 56L
  } else {
    $facts.Sections = [long][BitConverter]::ToUInt16($head, 2)
    $symbols = [long][BitConverter]::ToUInt32($head, 8)
    $symbolBytes = 18L * [BitConverter]::ToUInt32($head, 12)
    $table = 20L + [BitConverter]::ToUInt16($head, 16)
  }
  $facts.Stamp = [BitConverter]::ToUInt32($head, $facts.StampAt)
  if ($facts.Sections -eq 0) { $facts.Problem = 'its header names no section'; return $facts }
  if ($table + 40 * $facts.Sections -gt $Size) { $facts.Problem = 'its section table ends past the file'; return $facts }
  $rows = Read-StreamBytes $Stream ($Offset + $table) ([int](40 * $facts.Sections))
  for ($i = 0; $i -lt $facts.Sections; $i++) {
    $row = 40 * $i
    $raw = [long][BitConverter]::ToUInt32($rows, $row + 20)
    $relocations = [long][BitConverter]::ToUInt16($rows, $row + 32)
    # Uninitialized data (0x80) has a size and no bytes.
    if ($raw -ne 0 -and -not ([BitConverter]::ToUInt32($rows, $row + 36) -band 0x80) -and
        $raw + [BitConverter]::ToUInt32($rows, $row + 16) -gt $Size) {
      $facts.Problem = "section $($i + 1)'s data ends past the file"
      return $facts
    }
    if ($relocations -gt 0 -and [BitConverter]::ToUInt32($rows, $row + 24) + 10 * $relocations -gt $Size) {
      $facts.Problem = "section $($i + 1)'s relocations end past the file"
      return $facts
    }
  }
  # The string table follows the symbols and begins with its own length, itself included.
  $strings = $symbols + $symbolBytes
  if ($symbols -ne 0) {
    if ($strings + 4 -gt $Size) { $facts.Problem = 'its symbol table ends past the file'; return $facts }
    $length = [BitConverter]::ToUInt32((Read-StreamBytes $Stream ($Offset + $strings) 4), 0)
    if ($strings + $length -gt $Size) { $facts.Problem = 'its string table ends past the file' }
  }
  return $facts
}

# The members of an archive whose file name is -Leaf: Offset (of the member's own bytes) and Size.
# None when the stream is no archive; the walk stops at a member header that is not one.
function Find-LibraryMember([System.IO.Stream]$Stream, [string]$Leaf) {
  $found = New-Object System.Collections.Generic.List[object]
  $ascii = [System.Text.Encoding]::ASCII
  if (-not [string]::Equals($ascii.GetString((Read-StreamBytes $Stream 0 8)), "!<arch>`n", [System.StringComparison]::Ordinal)) { return @() }
  $names = ''
  $at = 8L
  while ($at + 60 -le $Stream.Length) {
    $head = Read-StreamBytes $Stream $at 60
    if ($head[58] -ne 0x60 -or $head[59] -ne 0x0a) { break }
    $name = $ascii.GetString($head, 0, 16).TrimEnd()
    $size = 0L
    if (-not [long]::TryParse($ascii.GetString($head, 48, 10).Trim(), [ref]$size)) { break }
    $at += 60
    if ($name -eq '//') {
      $names = $ascii.GetString((Read-StreamBytes $Stream $at ([int]$size)))
    } elseif ($name -match '^/(\d+)$' -and [int]$Matches[1] -lt $names.Length) {
      $name = ($names.Substring([int]$Matches[1]) -split '[\0\n]', 2)[0]
    }
    if ((Get-PathLeaf $name.TrimEnd('/')) -ieq $Leaf) { $found.Add([pscustomobject]@{ Offset = $at; Size = $size }) }
    $at += $size + ($size % 2)
  }
  return $found.ToArray()
}

# Where -Count bytes of two streams differ: First and FirstPastStamp (the first outside the four
# bytes at -StampAt), -1 for nowhere, and Different, a count that stops at 4,096 (Stopped). A stream
# that ends before the other differs where it ends, counted once: nothing after it is compared.
function Compare-StreamBytes([System.IO.Stream]$One, [long]$OneAt, [System.IO.Stream]$Two, [long]$TwoAt, [long]$Count, [long]$StampAt = -1) {
  $result = [pscustomobject]@{ First = -1L; FirstPastStamp = -1L; Different = 0; Stopped = $false }
  for ($at = 0L; $at -lt $Count -and -not $result.Stopped; $at += 65536) {
    $size = [int][Math]::Min(65536, $Count - $at)
    $x = Read-StreamBytes $One ($OneAt + $at) $size
    $y = Read-StreamBytes $Two ($TwoAt + $at) $size
    if ([System.Linq.Enumerable]::SequenceEqual([byte[]]$x, [byte[]]$y)) { continue }
    $shared = [Math]::Min($x.Length, $y.Length)
    for ($i = 0; $i -lt $shared; $i++) {
      if ($x[$i] -eq $y[$i]) { continue }
      $where = $at + $i
      if ($result.First -lt 0) { $result.First = $where }
      if ($result.FirstPastStamp -lt 0 -and ($StampAt -lt 0 -or $where -lt $StampAt -or $where -ge $StampAt + 4)) { $result.FirstPastStamp = $where }
      $result.Different++
      if ($result.Different -ge 4096) { $result.Stopped = $true; break }
    }
    if ($x.Length -ne $y.Length -and -not $result.Stopped) {
      if ($result.First -lt 0) { $result.First = $at + $shared }
      if ($result.FirstPastStamp -lt 0) { $result.FirstPastStamp = $at + $shared }
      $result.Different++
      break
    }
  }
  return $result
}

# compiled is $null where the header was not read, or holds no time.
function ConvertTo-ObjectEntry($Facts) {
  $compiled = if ($Facts.Stamp -ne 0) {
    [DateTimeOffset]::FromUnixTimeSeconds([long]$Facts.Stamp).UtcDateTime.ToString('yyyy-MM-ddTHH:mm:ssZ', [cultureinfo]::InvariantCulture)
  }
  return [ordered]@{ bytes = $Facts.Size; sections = $Facts.Sections; compiled = $compiled; problem = $Facts.Problem }
}

<#
.SYNOPSIS
  What one refused object looks like: object (bytes, sections, compiled, problem), member (the same
  object inside the kept library, with same_as_object), again (the object compiled again) and how the
  two compiles differ. -Archive and -Again are $null where there is none, and so are their entries.
#>
function Compare-KeptObject([System.IO.Stream]$Object, [System.IO.Stream]$Archive, [string]$Leaf, [System.IO.Stream]$Again) {
  $was = Read-CoffFacts $Object
  $finding = [ordered]@{
    object = ConvertTo-ObjectEntry $was; member = $null; again = $null
    first_difference = -1L; bytes_different = 0; count_stopped = $false; only_time_stamp = $false
  }
  if ($Archive) {
    foreach ($place in @(Find-LibraryMember $Archive $Leaf)) {
      $same = $place.Size -eq $was.Size -and (Compare-StreamBytes $Object 0 $Archive $place.Offset $was.Size).First -lt 0
      $finding.member = ConvertTo-ObjectEntry (Read-CoffFacts $Archive $place.Offset $place.Size)
      $finding.member.same_as_object = $same
      if ($same) { break }
    }
  }
  if ($Again) {
    $now = Read-CoffFacts $Again
    $finding.again = ConvertTo-ObjectEntry $now
    $difference = Compare-StreamBytes $Object 0 $Again 0 ([Math]::Min($was.Size, $now.Size)) $was.StampAt
    $finding.first_difference = $difference.First
    $finding.bytes_different = $difference.Different
    $finding.count_stopped = $difference.Stopped
    $finding.only_time_stamp = $was.Size -eq $now.Size -and $difference.FirstPastStamp -lt 0
  }
  return $finding
}

# That finding as the one line `tools/dev.ps1 build` prints.
function Format-KeptObject([string]$Name, $Finding) {
  $say = { param($entry) "$($entry.bytes) B, $($entry.sections) sections, $(if ($entry.problem) { $entry.problem } else { 'well formed' })" }
  $text = "build: $Name as refused: $(& $say $Finding.object)"
  if ($null -ne $Finding.member) {
    $text += if ($Finding.member.same_as_object) { '; its library held the same bytes' } else { "; its library held others: $(& $say $Finding.member)" }
  }
  if ($null -eq $Finding.again) { return "$text; not compiled again" }
  $text += "; compiled again: $(& $say $Finding.again), "
  if ($Finding.only_time_stamp) { return $text + 'the same but for its time stamp' }
  if ($Finding.first_difference -lt 0) { return $text + 'the same as far as the shorter goes' }
  $many = if ($Finding.count_stopped) { "at least $($Finding.bytes_different)" } else { "$($Finding.bytes_different)" }
  return $text + "$many bytes different, the first at $($Finding.first_difference)"
}

Export-ModuleMember -Function Get-CheckoutKind, ConvertFrom-CcacheVersion, Find-Ccache, Get-CcachePlan, Get-CcacheConfigureArgs,
  Test-CcacheReconfigure, Read-CachedLauncher, Find-CorruptObjectError, ConvertFrom-NinjaQueryInput, Resolve-LinkedLibrary,
  Get-CorruptObjectRepair, Find-CorruptImage, Repair-CorruptImage, Get-ShaderCachePlan, Get-ShaderCacheConfigureArgs, Test-ShaderCacheReconfigure,
  Read-CachedShaderCacheDir, ConvertFrom-CcacheStatistics, Get-CcacheStatistics, Format-CcacheReport,
  ConvertTo-NinjaPath, ConvertFrom-NinjaQueryOutput, Get-LinkResult, Get-LoneLinkRetry,
  Test-WholeLink, Test-LinkedBefore, Read-CoffFacts, Find-LibraryMember, Compare-StreamBytes, Compare-KeptObject, Format-KeptObject
