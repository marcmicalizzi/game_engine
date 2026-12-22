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
# ("..\..\core\base\src\assert.cpp") rather than absolute. A debugger opened on such a build can show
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
# (so a cache entry, if that is where the bad bytes were, is replaced rather than served again),
# and runs the build once more. These are the pure parts, tested on canned logs in
# tools/linux-build.Tests.ps1.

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

Export-ModuleMember -Function Get-CheckoutKind, ConvertFrom-CcacheVersion, Find-Ccache, Get-CcachePlan, Get-CcacheConfigureArgs,
  Test-CcacheReconfigure, Read-CachedLauncher, Find-CorruptObjectError, ConvertFrom-NinjaQueryInput, Resolve-LinkedLibrary,
  Get-CorruptObjectRepair, Get-ShaderCachePlan, Get-ShaderCacheConfigureArgs, Test-ShaderCacheReconfigure,
  Read-CachedShaderCacheDir, ConvertFrom-CcacheStatistics, Get-CcacheStatistics, Format-CcacheReport
