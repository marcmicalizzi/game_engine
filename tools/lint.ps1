#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Banned-pattern lint for engine sources (docs/plan/11-performance-principles.md section 11.2).

.DESCRIPTION
  Scans engine source directories for node-based standard containers and ownership
  types that are replaced by core/containers, exception usage, and includes that are
  confined to part of the tree, and fails if any appear outside the allowed locations.
  A line may opt out with a trailing comment:

      // engine-lint: allow-std-container <reason>
      // engine-lint: allow-std-function <reason>
      // engine-lint: allow-exceptions <reason>
      // engine-lint: allow-flecs <reason>
      // engine-lint: allow-temp-path <reason>
      // engine-lint: allow-vulkan <reason>
      // engine-lint: allow-html-sink <reason>   (apps/engine_shell/; in its HTML, an HTML comment)
      // engine-lint: allow-libm <reason>        (the reason is required)
      // engine-lint: allow-raw-new <reason>     (the reason is required)

  A file may opt out entirely with the same marker anywhere in its first 5 lines.

  Allowed locations without a marker: tools/, tests/ directories, bench/ directories,
  third_party/, build/ — except for rules that name their own `AllowedPaths`, which
  are confined to those paths wherever they appear, and rules whose Scope is 'test',
  which apply *only* inside tests/ and bench/ directories and nowhere else. A rule with a
  `PathPattern` applies only to files whose repository-relative path matches it, and a rule
  with `CodeOnly` reads a line with its comments removed.

  One rule is about modules rather than lines (`size-table`): every module `engine_module(...)`
  declares has a compiled tests/size_table.cpp with at least one entry, or a line with its reason in
  tools/size-table-exemptions.txt.

  One rule reads how a test opens its device (`test-device-profile`): options made in a file under a
  tests/ directory carry the run's device profile (docs/ci/test-device-profile.md). Its marker, on
  the line, the line above or in the file's first five lines, the reason required:

      // engine-lint: allow-test-device-profile <reason>

  One rule reads the browser shell rather than C++ (`shell-html-sink`): every .js and .html file of
  apps/engine_shell/ puts other clients' text on the page as text and names no HTML sink.

  One rule reads committed scripts and launch configurations (`person-flag`): a PowerShell script or
  module, a batch file, a shell script, a CI workflow, a CMake file, or a launch.json or tasks.json
  that starts engine-editor passes it no --person or --person-role, since a review item for a person
  is closed by a person (AGENTS.md). Its marker, on the line, in a comment of the file's own kind:

      # engine-lint: allow-person-flag <reason>

  One rule reads the tools' own PowerShell (`culture-format`): no script or module under tools/,
  tests included, formats with `P` or `C`, whose text differs between Windows' culture and the
  invariant one a Linux container runs (docs/ci/tool-output.md). Its marker, on the line:

      # engine-lint: allow-culture-format <reason>
#>
[CmdletBinding()]
param(
  [string]$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
)

$ErrorActionPreference = 'Stop'

$engineRoots = @('core', 'foundation', 'domain', 'systems', 'apps', 'game')
# `tools/` and the shared `tests/` directory are outside the engine tree and are deliberately not
# held to the container, exception, or include rules — AGENTS.md says so. They are scanned anyway,
# for the rules whose Scope is 'test': those are not about what engine code may contain but about
# what a *test* may do to the machine it runs on, and a test under tools/ runs on the same machine.
$scanRoots = ($engineRoots + @('tools', 'tests')) |
  ForEach-Object { Join-Path $Root $_ } | Where-Object { Test-Path $_ }

# A rule with `AllowedPaths` is a *confinement* rule: the pattern is legal inside those
# directories — including their tests and benches — and illegal everywhere else it is scanned.
# `Scope = 'all'` says so, because the tests/ and bench/ exemption that makes sense for a
# container choice makes no sense for an include that decides which modules a library reaches.
# `Scope = 'test'` is the mirror image: the rule applies inside tests/ and bench/ directories and
# only there.
$rules = @(
  @{ Name = 'std-container'; Marker = 'allow-std-container'; Scope = 'engine'
     Pattern = 'std::(map|multimap|set|multiset|unordered_map|unordered_multimap|unordered_set|unordered_multiset|list|forward_list|deque|shared_ptr|weak_ptr|make_shared)\b'
     Message = 'banned node-based container or shared ownership; use core/containers or unique ownership' },
  # AGENTS.md bans std::function "in hot paths", and a lint cannot tell a hot path, so the rule is
  # the container rule's shape: every use in engine code outside tests and benches is reported, and
  # a use in cold initialisation says so with the marker and its reason. A type-erased callable
  # allocates for a capture past its small buffer and calls through a pointer the optimiser cannot
  # see through; the engine's callbacks are a function pointer and a context (core/jobs' Job,
  # sim::TimingWheel, store::EventLog's visitors) or a template parameter. Comments are not read
  # (`CodeOnly`): the five places that say why they do not use one are not uses.
  @{ Name = 'std-function'; Marker = 'allow-std-function'; Scope = 'engine'; CodeOnly = $true
     Pattern = 'std::(move_only_function|copyable_function|function)\b'
     Message = 'std::function in engine code; take a function pointer and a context, or a template parameter, or mark cold initialisation with // engine-lint: allow-std-function <reason>' },
  @{ Name = 'exceptions'; Marker = 'allow-exceptions'; Scope = 'engine'
     Pattern = '^\s*(throw\b|try\s*\{|catch\s*\()|\bstd::(exception|runtime_error|logic_error)\b'
     Message = 'exceptions are not used across engine code; return a result' },
  # ADR-0028 seam 5. flecs is exposed directly and deliberately not wrapped, which only stays a
  # bounded decision if the set of modules that can see it is bounded: the cost of ever replacing
  # it is "rewrite the system bodies and queries", and that is only true while physics, nav, anim,
  # gfx, geometry, sim, store and everything in core/ and foundation/ have never heard of it.
  # Bridging code between an ECS-free module and the world lives in systems/.
  @{ Name = 'flecs-include'; Marker = 'allow-flecs'; Scope = 'all'
     Pattern = '^\s*#\s*include\s*[<"]flecs'
     AllowedPaths = @('domain/ecs', 'systems', 'game')
     Message = 'flecs.h belongs to domain/ecs, systems/ and game/ (ADR-0028 seam 5); lower modules stay ECS-free and bridging code lives in systems/' },
  # AGENTS.md "Test hygiene". A path a test computes from the system temp directory is a path the
  # *next copy of that test* computes identically: another worktree's build, a release suite beside
  # a debug one, a second agent, a developer running the suite while CI runs it. The two runs then
  # delete each other's fixtures, and the failure wears a convincing disguise (fails in a full run,
  # passes when re-run alone). Nineteen files got this wrong before it was noticed, which is why it
  # is a lint and not a review item. `engine::test::TempDir` names the directory instead, and
  # tests/support is the one place allowed to say `temp_directory_path`, because that is where
  # TempDir computes the root all of this lives under.
  @{ Name = 'test-temp-path'; Marker = 'allow-temp-path'; Scope = 'test'
     Pattern = '\btemp_directory_path\b|\btmpnam\b|\bGetTempPath[AW2]?\b|\bgetenv\s*\(\s*"(TEMP|TMP|TMPDIR)"'
     AllowedPaths = @('tests/support')
     # `Pending` is a deadline, not an exemption: a path listed here is known to be wrong and is
     # being converted by whoever owns it, so the lint reports it on every run and still exits 0.
     # Empty since 2026-09-18, when the last fixed temp names (engine-view's kept fixture copies)
     # went; keep it empty.
     Pending = @()
     Message = 'a test or bench names no path under the system temp directory; take scratch space from engine::test::TempDir (<test_temp_dir.h>), see AGENTS.md "Test hygiene"' },
  # docs/subsystems/gfx.md, "The RHI surface and the backend surface"; plan 10 §10.6, 2026-09-25.
  # A public header is what every module that includes it compiles against, so a Vulkan type in
  # one is a Vulkan dependency in all of them — and a second backend (D3D12 behind plan 08 §8.3's
  # trigger, or a console's API) cannot live beside a renderer whose headers say VkBuffer. Until
  # 2026-09-25 eleven of gfx's seventeen public headers and the renderer's did, and the leak grew
  # every week, which is why this is a lint and not a review item. The backend's own headers live
  # under the two named `backend/vulkan/` directories and are the only ones allowed to. Comments
  # are not read (`CodeOnly`): naming the Vulkan extension a capability comes from is
  # documentation of the backend, not a type the includer compiles against. The marker exists for
  # a stated exception; the exemptions are meant to be zero, and are.
  @{ Name = 'vulkan-in-public-header'; Marker = 'allow-vulkan'; Scope = 'all'; CodeOnly = $true
     PathPattern = '(^|/)include/'
     Pattern = '\bVk[A-Z]\w+|\bVK_[A-Z][A-Z0-9_]*|^\s*#\s*include\s*[<"](vulkan/|volk\.h|vk_mem_alloc\.h)'
     AllowedPaths = @('domain/gfx/include/domain/gfx/backend/vulkan',
                      'foundation/window/include/foundation/window/backend/vulkan')
     # The rule landed with 217 lines in fourteen headers on this list; the change that moved gfx,
     # the renderer and the window onto the engine's vocabulary emptied it the same day. Keep it
     # empty.
     Pending = @()
     Message = 'a public header names no Vulkan type, constant or header; say it in the engine''s vocabulary (domain/gfx/rhi.h) or put it in a backend/vulkan/ header, see docs/subsystems/gfx.md "The RHI surface and the backend surface"' },
  # The other half of the same decision: the backend header set, and the Vulkan, volk and VMA
  # headers behind it, are confined to the modules that own a device, a swapchain or a surface —
  # gfx itself and its tests, the window system's surface glue, and engine-view, which presents.
  # `systems/renderer` records into an image the caller names and needs none of it; were it to
  # include the backend, a second backend could not run it. The build enforces this as well (only
  # targets that link engine::gfx_vulkan see volk.h); the lint says why, and says it first.
  @{ Name = 'vulkan-backend-include'; Marker = 'allow-vulkan'; Scope = 'all'
     Pattern = '^\s*#\s*include\s*[<"](domain/gfx/backend/|foundation/window/backend/|vulkan/|volk\.h|vk_mem_alloc\.h)'
     AllowedPaths = @('domain/gfx', 'foundation/window', 'apps/engine_view', 'apps/engine_editor')
     Message = 'the Vulkan backend set (domain/gfx/backend/vulkan/, foundation/window/backend/vulkan/, volk, VMA, vulkan/*) is included only by domain/gfx, foundation/window and the two apps that present, apps/engine_view and apps/engine_editor; everything else uses the engine''s RHI vocabulary, see docs/subsystems/gfx.md "The RHI surface and the backend surface"' },
  # docs/ci/what-to-run.md, "The off-configurations' GPU cases" (roadmap T77, 2026-11-09). A module
  # whose tests are registered CONFIG_INVARIANT (engine_module_tests: the renderer and gfx) has its
  # GPU cases run in the all-on suite only; the off-configurations run them with no GPU
  # (`tools/dev.ps1 test -SkipInvariantGpu`). That is only sound while the module is the same code
  # in every configuration, so a preprocessor conditional on a capability switch in any of its
  # files is reported. Which modules: every directory whose CMakeLists.txt says CONFIG_INVARIANT
  # outside a comment, read here so the rule and the registration cannot disagree. The CMake half,
  # a capability conditional in that CMakeLists.txt around anything but its tests, stops the
  # configure (_engine_check_config_invariant in cmake/EngineModule.cmake).
  @{ Name = 'config-invariant-conditional'; Marker = 'allow-config-conditional'; Scope = 'all'
     PathPattern = & {
       $dirs = @(foreach ($r in @('core', 'foundation', 'domain', 'systems', 'apps', 'game')) {
         $d = Join-Path $Root $r
         if (Test-Path -LiteralPath $d) {
           Get-ChildItem -LiteralPath $d -Recurse -Filter CMakeLists.txt -File |
             Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' -and
                            (@(Get-Content -LiteralPath $_.FullName) -replace '#.*$', '' -match '\bCONFIG_INVARIANT\b') } |
             ForEach-Object { ([IO.Path]::GetRelativePath($Root, $_.DirectoryName)) -replace '\\', '/' }
         }
       })
       if ($dirs.Count -eq 0) { '(?!)' } else { '^(' + (($dirs | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')/' }
     }
     Pattern = '^\s*#\s*(if|ifdef|ifndef|elif|elifdef|elifndef)\b.*\b(ENGINE_WITH_\w+|ENGINE_MINIMAL)\b'
     Message = 'a CONFIG_INVARIANT module is the same code in every configuration, so its GPU cases run in the all-on suite only; a conditional on a capability switch here makes the off-configurations skip code they build differently. Drop CONFIG_INVARIANT from its engine_module_tests() or remove the conditional, see docs/ci/what-to-run.md "The off-configurations'' GPU cases"' },
  # ADR-0072 and docs/subsystems/protocol.md, "The task ledger and review items". A person's review
  # item was first closed by any call whose working role had `Role::human` set, and a call names
  # its own role: an agent typed `--role reviewer` and was a person. How a caller is known to be a
  # person is now one field, `Caller::human_via`, set in one place (`resolve_caller`), and the flag
  # it is set from is read in policy.cpp and nowhere else, so the next check written by copying
  # this one cannot read the working role's flag. Comments are not read.
  @{ Name = 'human-flag'; Marker = 'allow-human-flag'; Scope = 'all'; CodeOnly = $true
     Pattern = '(->|\.)human\b'
     AllowedPaths = @('domain/protocol/src/policy.cpp')
     Message = 'Role::human is read only in domain/protocol/src/policy.cpp; a check that a caller is a person reads Caller::human_via (domain/protocol/policy.h), never the role''s flag, see docs/subsystems/protocol.md "The task ledger and review items"' },
  # docs/subsystems/geometry.md, "The same bytes from every toolchain"; roadmap T248 (W215's
  # independent read, 2026-11-30). A cluster container, a built texture, a wind-field tile and a
  # broken solid (roadmap S47) are functions of their source and options, not of the C library that built the tool, and the C
  # library's transcendentals are not correctly rounded: MSVC's CRT, glibc and LLVM's libc differ
  # in the last bit, and a last bit can move a decision. A golden only records the bytes three
  # toolchains agree on: with std::pow and std::log put back, the wind field's did not move on
  # MSVC. So the call itself is refused on these five modules' engine code (their tests and
  # benches make inputs and references, and are not read), domain/atlas's since roadmap G7: its
  # rebake made its sRGB tables with std::pow (xatlas's own calls are not this rule's to see:
  # roadmap G328). The way out is core/math's
  # deterministic ports (engine::det, <core/math/deterministic.h>: the same bits everywhere), sqrt,
  # which IEEE rounds correctly, or a reviewed marker on a use that decides no byte (a measurement
  # a report prints, a validator's slack), and this marker must say why. A wrapper elsewhere that
  # calls the library (core/math's slerp, quat_from_axis_angle, perspective) is not seen; the
  # builders call none today. Comments are not read, and the names are matched case-sensitively
  # (`Log(`, `Exp(` would be the engine's own).
  @{ Name = 'libm'; Marker = 'allow-libm'; Scope = 'engine'; CodeOnly = $true; MarkerReason = $true; CaseSensitive = $true
     PathPattern = '^domain/(atlas|geometry|texture|wind_field|fracture)/'
     Pattern = '(?:(?<![\w:.>])|(?<=\bstd::)|(?<=(?<![\w>])::))(?:a?sinh?|a?cosh?|a?tanh?|atan2|sincos|pow|exp|exp2|expm1|log|log2|log10|log1p|hypot|cbrt|erfc?|tgamma|lgamma)[fl]?\s*\('
     # The Loop limit operator's masks (seven lines) are a build output through the C library's
     # cos, sin and tan. Enumerated against engine::det over every valence to 65,536 (the fans to
     # 1,024), 63,695 of 1,901,054 values differ on MSVC by up to 7 ulp
     # (domain/geometry/tests/limit_mask_libm_tests.cpp), so the move changes built bytes: a cache
     # version and the determinism pins. Roadmap T370 makes it and empties this list.
     Pending = @('domain/geometry/src/limit_surface.cpp')
     Message = 'a C library transcendental rounds differently on MSVC, glibc and LLVM''s libc, and these modules'' bytes are the same from every toolchain: call engine::det (<core/math/deterministic.h>) or sqrt, or mark a use that decides no byte with // engine-lint: allow-libm <reason>, see docs/subsystems/geometry.md "The same bytes from every toolchain"' },
  # Plan 08 §8.1's banned patterns, the first of three (roadmap T15, batch 92). A raw new or delete
  # is an owner the type system does not know about: a path that returns early leaks it, and a
  # second path deletes it twice. Engine code owns through core/containers, std::unique_ptr
  # (make_unique, or make_unique_for_overwrite for a buffer left uninitialised on purpose) and the
  # registration points' "function pointer and a context". Not reported: a placement new, which
  # constructs in storage something else owns; `= delete`; `operator new` and `operator delete`;
  # and `delete static_cast<T*>(context)`, the close half of an ops table's context (the open half
  # is make_unique(...).release(), or a marked new). Strings and comments are not read. A use that
  # stays, the marker with its reason: an intrusive count's last release, a third-party API's own
  # ownership (Jolt's Ref and global factory), a deleter, a deliberate leak to process exit.
  # `Pending` lists the files T15's count found owning raw pointers that unique ownership would
  # hold, of which the renderer's two files are left: reported, exit 0, and
  # emptied by roadmap T369.
  @{ Name = 'raw-new'; Marker = 'allow-raw-new'; Scope = 'engine'; CodeOnly = $true; StripStrings = $true
     MarkerReason = $true; CaseSensitive = $true
     Pattern = '(?<![\w.>])(?<!\boperator\s*)new\s+(?!\()[A-Za-z_:]|(?<![\w.>])(?<!=\s*)(?<!\boperator\s*)delete\b(?!\s*static_cast\s*<\s*[\w:]+\s*\*\s*>\s*\(\s*\w+\s*\)\s*;)(\s*\[\s*\])?\s*[A-Za-z_(*:]'
     Pending = @('systems/renderer/src/reconstruction_pass.cpp',
                 'systems/renderer/src/scene_renderer.cpp')
     Message = 'a raw new or delete is an owner nothing tracks; own through core/containers or std::unique_ptr (make_unique), or a registration point''s context closed by delete static_cast<T*>(context), or mark a use that has to stay with // engine-lint: allow-raw-new <reason>, see docs/plan/08-toolchain.md §8.1' }
)

$violations = New-Object System.Collections.Generic.List[string]
$pending = New-Object System.Collections.Generic.List[string]
# Which rule's Pending entries still have a hit (roadmap T248, T15): an entry with none is refused
# after the scan, below, so a list only shrinks.
$pendingHits = @{}
$scanned = 0

# A path is inside one of a rule's allowed roots. Compared on the repository-relative path with
# forward slashes, so the answer does not depend on the platform's separator.
function Test-AllowedPath([string]$relative, [string[]]$allowed) {
  foreach ($prefix in $allowed) {
    if ($relative -eq $prefix -or $relative.StartsWith("$prefix/")) { return $true }
  }
  return $false
}

foreach ($dir in $scanRoots) {
  $files = Get-ChildItem -Path $dir -Recurse -Include *.h, *.hpp, *.cpp, *.inl -File |
    Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' }
  foreach ($file in $files) {
    # Reported with forward slashes whatever the platform, so a message is the same string on
    # Windows and on CI's Linux runners and a test can assert on it.
    $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
    $isTestOrBench = $file.FullName -match '[\\/](tests|bench)[\\/]'
    $inEngineTree = Test-AllowedPath $rel $engineRoots
    $scanned++
    # @() because Get-Content returns a bare string for a one-line file, and indexing a string
    # yields its characters: a one-line file's violation was read as the single character '#'.
    $lines = @(Get-Content -LiteralPath $file.FullName)
    $head = ($lines | Select-Object -First 5) -join "`n"
    foreach ($rule in $rules) {
      if ($rule.Scope -eq 'test') {
        if (-not $isTestOrBench) { continue }
      } else {
        # Everything that is not a 'test'-scoped rule is about engine code, and tools/ and the
        # shared tests/ directory are not engine code.
        if (-not $inEngineTree) { continue }
        if ($rule.Scope -ne 'all' -and $isTestOrBench) { continue }
      }
      if ($rule.PathPattern -and $rel -notmatch $rule.PathPattern) { continue }
      if ($rule.AllowedPaths -and (Test-AllowedPath $rel $rule.AllowedPaths)) { continue }
      # A rule with `MarkerReason` counts its marker only with a reason after it (the libm rule's
      # exceptions are reviewed one by one, and the reason is what the review read). The reason is on
      # the marker's own line: `$head` joins five lines, and a bare marker is not given the next.
      $markerRegex = if ($rule.MarkerReason) { "engine-lint:[ \t]*$($rule.Marker)[ \t]+\S" } else { "engine-lint:\s*$($rule.Marker)" }
      if ($head -match $markerRegex) { continue }
      for ($i = 0; $i -lt $lines.Count; $i++) {
        $line = $lines[$i]
        # A CodeOnly rule reads what the compiler reads: a `//` comment, a one-line `/* */` and a
        # line that continues a block comment (` * ...`) are dropped first. Good enough for the
        # tree's headers, which comment with `//`; a miss here is a missed report, never a false one.
        $code = $line
        if ($rule.CodeOnly) {
          # `StripStrings` empties a character and a string literal on the line first, so a log
          # message's "a new tile" is not a new-expression (a raw string over several lines is not
          # seen: a false report, which its marker answers).
          if ($rule.StripStrings) { $code = $code -replace "'(?:[^'\\]|\\.)'", "''" -replace '"(?:[^"\\]|\\.)*"', '""' }
          $code = $code -replace '/\*.*?\*/', '' -replace '//.*$', ''
          if ($code -match '^\s*(\*|/\*)') { $code = '' }
        }
        $hit = if ($rule.CaseSensitive) { $code -cmatch $rule.Pattern } else { $code -match $rule.Pattern }
        if ($hit -and $line -notmatch $markerRegex) {
          $message = $rule.Message
          if ($rule.MarkerReason -and $line -match "engine-lint:\s*$($rule.Marker)\b") {
            $message = "an $($rule.Marker) marker says why: engine-lint: $($rule.Marker) <reason>"
          }
          $report = "{0}:{1}: [{2}] {3}`n    {4}" -f $rel, ($i + 1), $rule.Name, $message, $line.Trim()
          if ($rule.Pending -and (Test-AllowedPath $rel $rule.Pending)) {
            $pending.Add($report)
            foreach ($entry in $rule.Pending) {
              if (Test-AllowedPath $rel @($entry)) { $pendingHits["$($rule.Name)|$entry"] = $true }
            }
          } else {
            $violations.Add($report)
          }
        }
      }
    }
  }
}

# `size-table` (AGENTS.md, "Size table"; ADR-0019, ADR-0027). "Every hot type has an entry in its
# module's tests/size_table.cpp" cannot be checked as written — a lint cannot tell a hot type — but
# what it rests on can: every module that `engine_module(...)` declares has a tests/size_table.cpp
# with at least one ENGINE_EXPECT_SIZE entry, that its CMakeLists.txt compiles (a table nothing
# builds pins nothing), or a line in tools/size-table-exemptions.txt saying why it has none and what
# would close it. The exemptions are one list the lint reads rather than a marker beside each
# module's tests because the list is where a reviewer sees every module without a table at once,
# because writing one needs no edit to a module that another change owns, and because the lint can
# hold it honest: a line with no reason, a line naming no module and a line for a module that has a
# table now are each refused, so the list only shrinks as tables arrive. Read from the root the lint
# is given, so a fixture tree brings its own.
$exemptRel = 'tools/size-table-exemptions.txt'
$exemptPath = Join-Path $Root $exemptRel
$exempt = @{}
if (Test-Path -LiteralPath $exemptPath) {
  $exemptLines = @(Get-Content -LiteralPath $exemptPath)
  for ($i = 0; $i -lt $exemptLines.Count; $i++) {
    $line = $exemptLines[$i]
    if ($line -match '^\s*(#|$)') { continue }
    if ($line -match '^\s*([^:\s]+)\s*:\s*(\S.*)$') {
      $exempt[$Matches[1].TrimEnd('/')] = $i + 1
    } else {
      $violations.Add(("{0}:{1}: [size-table] an exemption is ""<module directory>: <reason>"", and the reason says why the module has no table and what would close it`n    {2}" -f $exemptRel, ($i + 1), $line.Trim()))
    }
  }
}
$moduleDirs = @{}
foreach ($layer in $engineRoots) {
  $layerDir = Join-Path $Root $layer
  if (-not (Test-Path -LiteralPath $layerDir)) { continue }
  $lists = Get-ChildItem -Path $layerDir -Recurse -Filter CMakeLists.txt -File |
    Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' }
  foreach ($list in $lists) {
    $text = Get-Content -LiteralPath $list.FullName -Raw
    if ($text -notmatch '(?m)^\s*engine_module\s*\(') { continue }
    $dir = ([IO.Path]::GetRelativePath($Root, $list.DirectoryName)) -replace '\\', '/'
    $moduleDirs[$dir] = $true
    $table = Join-Path $list.DirectoryName 'tests/size_table.cpp'
    if (Test-Path -LiteralPath $table) {
      if (-not (Select-String -LiteralPath $table -Pattern '^\s*ENGINE_EXPECT_SIZE\s*\(' -Quiet)) {
        $violations.Add("$dir/tests/size_table.cpp:1: [size-table] a size table holds at least one ENGINE_EXPECT_SIZE(size, align, Type) entry; an empty one pins nothing, see AGENTS.md ""Size table""")
      }
      if ($text -notmatch 'size_table\.cpp') {
        $violations.Add("$dir/CMakeLists.txt:1: [size-table] tests/size_table.cpp is compiled by the module's tests (engine_module_tests SOURCES); a table nothing builds pins nothing")
      }
      if ($exempt.ContainsKey($dir)) {
        $violations.Add("${exemptRel}:$($exempt[$dir]): [size-table] $dir has a size table now; remove its exemption in the same change")
      }
    } elseif (-not $exempt.ContainsKey($dir)) {
      $violations.Add("$dir/CMakeLists.txt:1: [size-table] a module has tests/size_table.cpp with its hot, GPU-mirrored and on-disk types (ENGINE_EXPECT_SIZE(size, align, Type)), or a line in $exemptRel saying why it has none and what would close it; see AGENTS.md ""Size table""")
    }
  }
}
foreach ($dir in $exempt.Keys) {
  if (-not $moduleDirs.ContainsKey($dir)) {
    $violations.Add("${exemptRel}:$($exempt[$dir]): [size-table] $dir declares no module (no engine_module(...) in its CMakeLists.txt); remove the line")
  }
}

# `terrain-ungated` (renderer.md, "Ground materials by place"; 2026-10-24). A terrain root's layers
# and record are table entries no cluster names, whose fields mean what `sample_terrain_material`
# reads them as and nothing else (gfx::TerrainRecord, gfx::set_terrain_layer); a reader not gated on
# the root's `k_material_terrain_layers` flag would read a mask buffer's address as a material. So
# every shader call of it is held behind the flag: the flag is tested within the eight lines before
# the call. Shaders only, since nothing on the CPU evaluates a terrain material.
$terrainCall = '\bsample_terrain_material\s*\('
foreach ($dir in $scanRoots) {
  $shaders = Get-ChildItem -Path $dir -Recurse -Include *.slang -File |
    Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' }
  foreach ($file in $shaders) {
    $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
    $lines = @(Get-Content -LiteralPath $file.FullName)
    $scanned++
    for ($i = 0; $i -lt $lines.Count; $i++) {
      $code = $lines[$i] -replace '//.*$', ''
      if ($code -notmatch $terrainCall -or $code -match '^\s*MaterialSample\s+sample_terrain_material') { continue }
      $from = [Math]::Max(0, $i - 8)
      $window = ($lines[$from..$i] -join "`n")
      if ($window -notmatch 'k_material_terrain_layers' -and $lines[$i] -notmatch 'engine-lint:\s*allow-terrain-ungated') {
        $violations.Add(("{0}:{1}: [terrain-ungated] a call of sample_terrain_material is gated on the root's k_material_terrain_layers flag within the eight lines before it, since the entries it reads are a terrain's alone (renderer.md, ""Ground materials by place"")`n    {2}" -f $rel, ($i + 1), $lines[$i].Trim()))
      }
    }
  }
}

# `scene-read` (F55; docs/subsystems/scene_gen.md, "A scene file's one grammar"). A scene file is
# read in one place, `scene_gen::read_scene_text` (domain/scene_gen/src/scene_text.cpp): the strict
# parse, the fields read by their shape and the format, made once. Five readers each made their own
# until 2026-12-15, and a file the renderer took was refused by a walk ("live_water: expected an
# array"), so a new reader that goes round the home is refused here. A lint cannot know a type, so
# the rule reads what it can, per C++ file, comments dropped and the lines joined (so a call broken
# after its parenthesis is one call, reported at the line it starts on): the names the file declares
# with the type `scene::Scene` (or `engine::scene::Scene`, `const` before or after it), and a
# `read_json_text(` or `from_json(` whose first argument is one of them; or a `type_of<scene::Scene>`
# inside such a call's arguments, or before it on its line. Not seen: an unqualified `Scene` (inside
# `namespace engine::scene` or after a using-directive), a member or an element as the first argument
# (`from_json(fragment.scene, ...)`, `from_json(scenes[i], ...)`), a name given by `auto` or an
# alias, a template parameter, and the type found by its name at run time. A false report (another
# variable of the same name in the same file) is answered by the marker.
# An in-memory round trip that is not a file's reading (a fragment a test made, through its JSON and
# back) carries `engine-lint: allow-scene-read <reason>` on its line or the line above, the reason
# required. The home itself is the one file not read.
$sceneHome = @('domain/scene_gen/src/scene_text.cpp')
$sceneDecl = '(?<![\w:])(?:engine::)?scene::Scene\b(?:\s*const\b)?\s*[&*]?\s*(?:const\s+)?(?!const\b)([A-Za-z_]\w*)'
$sceneTypeOf = 'type_of\s*<\s*(?:engine::)?scene::Scene\s*>'
$sceneCall = '\b(?:read_json_text|from_json)\s*\('
# A type_of<scene::Scene> among a call's arguments (up to its statement's end, across lines), or
# before the call on its own line.
$sceneTypeOfRead = $sceneCall + '[^;]*?' + $sceneTypeOf + '|' + $sceneTypeOf + '[^;\n]*?' + $sceneCall
$sceneMarker = 'engine-lint:\s*allow-scene-read\b(.*)$'
$sceneMessage = 'a scene file is read through its one grammar, scene_gen::read_scene_text or read_scene_file_text (<domain/scene_gen/scene_text.h>), never by a read_json_text or from_json of an engine.scene.Scene of its own; an in-memory round trip that is not a file''s reading says so with // engine-lint: allow-scene-read <reason> on its line or the line above, see docs/subsystems/scene_gen.md "A scene file''s one grammar"'
foreach ($dir in $scanRoots) {
  $sources = Get-ChildItem -Path $dir -Recurse -Include *.h, *.hpp, *.cpp, *.inl -File |
    Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' }
  foreach ($file in $sources) {
    $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
    if ($rel -in $sceneHome) { continue }
    $raw = [IO.File]::ReadAllText($file.FullName)
    if (-not $raw.Contains('scene::Scene')) { continue }
    $lines = $raw.Replace("`r`n", "`n") -split "`n"
    $code = @(foreach ($line in $lines) {
      $c = $line -replace '/\*.*?\*/', '' -replace '//.*$', ''
      if ($c -match '^\s*(\*|/\*)') { '' } else { $c }
    })
    $joined = $code -join "`n"
    $names = @{}
    foreach ($m in [regex]::Matches($joined, $sceneDecl)) { $names[$m.Groups[1].Value] = $true }
    $patterns = @($sceneTypeOfRead)
    if ($names.Count -gt 0) {
      $alternatives = ($names.Keys | ForEach-Object { [regex]::Escape($_) }) -join '|'
      $patterns += '\b(?:read_json_text|from_json)\s*\(\s*&?\s*(?:' + $alternatives + ')\b'
    }
    # Each match is mapped back to the line it starts on: the count of line breaks before it.
    $hitLines = [System.Collections.Generic.SortedSet[int]]::new()
    foreach ($pattern in $patterns) {
      foreach ($m in [regex]::Matches($joined, $pattern)) {
        [void]$hitLines.Add(([regex]::Matches($joined.Substring(0, $m.Index), "`n")).Count)
      }
    }
    foreach ($i in $hitLines) {
      $marked = $null
      if ($lines[$i] -match $sceneMarker) { $marked = $Matches[1] }
      elseif ($i -gt 0 -and $lines[$i - 1] -match $sceneMarker) { $marked = $Matches[1] }
      if ($null -ne $marked) {
        if ($marked.Trim() -eq '') {
          $violations.Add(("{0}:{1}: [scene-read] an allow-scene-read marker says why: engine-lint: allow-scene-read <reason>`n    {2}" -f $rel, ($i + 1), $lines[$i].Trim()))
        }
        continue
      }
      $violations.Add(("{0}:{1}: [scene-read] {2}`n    {3}" -f $rel, ($i + 1), $sceneMessage, $lines[$i].Trim()))
    }
  }
}

# `test-device-profile` (roadmap T317; docs/ci/test-device-profile.md). `ENGINE_GFX_TEST_DEVICE`
# opens a test's device without what a weaker card lacks, and it reaches a case only where the case
# asks for it. A case that made options of its own ran on the card as it is while the run said it
# was the lower tier's, so a file under a tests/ directory that makes `gfx::DeviceOptions` without
# the profile is reported (a bench measures the card and is not read). A lint cannot follow a value,
# so the rule reads what it can, per C++ file, comments dropped and the lines joined:
#   - options made with braces, `gfx::DeviceOptions{...}`, `gfx::DeviceOptions o{...}` or `= {...}`,
#     a default argument among them, whose braces name no profile;
#   - options declared bare, `gfx::DeviceOptions o;`, when nothing before the next declaration of
#     that name gives them one: `o.overrides = ` from gfx::test_device_overrides() or
#     gfx::test_profile_overrides(...), or `o` handed to gfx_test::open_device or
#     gfx_test::device_options, which add it;
#   - `create({...})` on a name the file declares a `Device`.
# `gfx::DeviceOptions{}.field` reads a default and is not reported. Not seen: options from a helper
# of another file, a name given by `auto` or an alias, and an `overrides` assigned over afterwards.
# The home, raster_path.h, whose default arguments go through the profile, is not read. A case about
# the device itself, or one that needs what the lower tier lacks, says so with
# `engine-lint: allow-test-device-profile <reason>` on its line, the line above, or in the file's
# first five lines, the reason required. `Pending` lists the files not moved yet: reported, exit 0,
# and only ever shorter (T317's page says what each one waits for).
$profileRule = @{
  Name = 'test-device-profile'
  Pending = @('systems/water/tests/channel_relief_tests.cpp',
              'systems/water/tests/resolve_class_under_water_tests.cpp',
              'systems/water/tests/resolve_class_water_tests.cpp')
}
$profileHome = @('domain/gfx/tests/raster_path.h')
$profileSource = '\btest_(?:device|profile)_overrides\s*\('
# Braces up to three deep, their inside captured; a lambda's `-> gfx::DeviceOptions {` is a body.
$profileMade = '(?<!->\s*(?:engine::)?(?:gfx::)?)\bDeviceOptions\s*&?\s*(?:\w+\s*)?(?:=\s*)?\{((?:[^{}]|\{(?:[^{}]|\{[^{}]*\})*\})*)\}(?!\s*\.)'
$profileBare = '\bDeviceOptions\s+(\w+)\s*;'
$profileDevice = '\bDevice\s*&?\s*(\w+)\s*[;,)]'
$profileMarker = 'engine-lint:[ \t]*allow-test-device-profile\b(.*)$'
$profileMessage = 'a test opens its device as the run''s device profile asks (ENGINE_GFX_TEST_DEVICE), or a run as the weaker card tests the stronger one: test::open_device (<test_gpu_device.h>), gfx_test::open_device in gfx''s tests, renderer_test::device_options() in the renderer''s and the water''s; a case about the device itself, or one that needs what the lower tier lacks, says so with // engine-lint: allow-test-device-profile <reason>, see docs/ci/test-device-profile.md'
foreach ($dir in $scanRoots) {
  $sources = Get-ChildItem -Path $dir -Recurse -Include *.h, *.hpp, *.cpp, *.inl -File |
    Where-Object { $_.FullName -notmatch '[\\/](third_party|build|_deps)[\\/]' }
  foreach ($file in $sources) {
    $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
    if ($rel -notmatch '(^|/)tests/' -or $rel -in $profileHome) { continue }
    $raw = [IO.File]::ReadAllText($file.FullName)
    if (-not $raw.Contains('Device')) { continue }
    $lines = $raw.Replace("`r`n", "`n") -split "`n"
    if (@($lines | Select-Object -First 5) -match 'engine-lint:[ \t]*allow-test-device-profile[ \t]+\S') { continue }
    $code = @(foreach ($line in $lines) {
      $c = $line -replace '/\*.*?\*/', '' -replace '//.*$', ''
      if ($c -match '^\s*(\*|/\*)') { '' } else { $c }
    })
    $joined = $code -join "`n"
    $starts = [System.Collections.Generic.List[int]]::new()
    foreach ($m in [regex]::Matches($joined, $profileMade)) {
      if ($m.Groups[1].Value -cnotmatch $profileSource) { $starts.Add($m.Index) }
    }
    $bare = @([regex]::Matches($joined, $profileBare))
    for ($b = 0; $b -lt $bare.Count; $b++) {
      $name = $bare[$b].Groups[1].Value
      $end = $joined.Length
      for ($n = $b + 1; $n -lt $bare.Count; $n++) {
        if ($bare[$n].Groups[1].Value -ceq $name) { $end = $bare[$n].Index; break }
      }
      $region = $joined.Substring($bare[$b].Index, $end - $bare[$b].Index)
      $given = "\b$name\.overrides\s*=[^;]*$profileSource|\bgfx_test::(?:open_device|device_options)\s*\([^;]*\b$name\b"
      if ($region -cnotmatch $given) { $starts.Add($bare[$b].Index) }
    }
    $devices = @([regex]::Matches($joined, $profileDevice) | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique -CaseSensitive)
    if ($devices.Count -gt 0) {
      $braced = '\b(?:' + ($devices -join '|') + ')\s*(?:\.|->)\s*create\s*\(\s*\{([^;]*)'
      foreach ($m in [regex]::Matches($joined, $braced)) {
        if ($m.Groups[1].Value -cnotmatch $profileSource) { $starts.Add($m.Index) }
      }
    }
    $hitLines = [System.Collections.Generic.SortedSet[int]]::new()
    foreach ($start in $starts) {
      [void]$hitLines.Add(([regex]::Matches($joined.Substring(0, $start), "`n")).Count)
    }
    foreach ($i in $hitLines) {
      $marked = $null
      if ($lines[$i] -match $profileMarker) { $marked = $Matches[1] }
      elseif ($i -gt 0 -and $lines[$i - 1] -match $profileMarker) { $marked = $Matches[1] }
      if ($null -ne $marked) {
        if ($marked.Trim() -eq '') {
          $violations.Add(("{0}:{1}: [test-device-profile] an allow-test-device-profile marker says why: engine-lint: allow-test-device-profile <reason>`n    {2}" -f $rel, ($i + 1), $lines[$i].Trim()))
        }
        continue
      }
      $report = "{0}:{1}: [test-device-profile] {2}`n    {3}" -f $rel, ($i + 1), $profileMessage, $lines[$i].Trim()
      if ($rel -in $profileRule.Pending) {
        $pending.Add($report)
        $pendingHits["$($profileRule.Name)|$rel"] = $true
      } else {
        $violations.Add($report)
      }
    }
  }
}

# `machine-path` (docs/ci/machine-paths.md; roadmap T175). The repository is public and outlives
# every checkout, so no tracked text file names a path of the machine it was written on: a user's
# profile (`<drive>:\Users\<name>`, `/home/<name>`, `/Users/<name>`, and their Git Bash and WSL
# spellings), the workspace folder at a drive's root that holds the checkouts (`<drive>:\workspace`,
# `/<drive>/workspace`), or an absolute path into one of the harness's worktrees
# (`...\.claude\worktrees\agent-<hex>` or `slot-<n>`). What is the same on every machine passes: a
# toolchain's install folder, a placeholder (`<dir>`, `...`, `%USERNAME%`, `$env:X`), a neutral name
# a test or an example uses for "somebody" (`someone`, `runner`), a sample drive that stands for
# "another disk" (`D:\games`, `E:\cc`). Every tracked file is read, not only C++ — the 243 lines this
# rule was written from were pages, scripts, READMEs, a CMake file and two tests — and a file is
# skipped only when it is binary (a NUL in its first 8,000 bytes, git's own test). The way out is a
# line's marker with its reason (`engine-lint: allow-machine-path <reason>`, in any comment syntax)
# or a line of tools/machine-path-exemptions.txt (`<file>: <reason>`) for a file that cannot carry
# one — an accepted ADR is never edited — and the list refuses a line with no reason, a line naming
# no tracked file and a line for a file the rule no longer finds anything in, so it only shrinks.
$neutralNames = '(?i:someone|somebody|user|username|you|me|name|runner|public|default|shared|all users)(?=[\\/''"`\s,;:)\]]|$)'
$placeholderLead = '[<%$*{.…]'
$machinePathRules = @(
  # A Windows profile: <drive>:\Users\<name>, and the Git Bash and WSL spellings /c/Users/<name> and
  # /mnt/c/Users/<name>.
  ('(?i)(?<![A-Za-z0-9])[A-Za-z]:[\\/]+(?:Users|Documents and Settings)[\\/]+(?!' + $neutralNames + ')(?!' + $placeholderLead + ')[^\\/\s''"`<>|]+'),
  ('(?i)(?<![\w./~-])/(?:mnt/)?[a-z]/Users/(?!' + $neutralNames + ')(?!' + $placeholderLead + ')[A-Za-z0-9._-]+'),
  # A POSIX profile: /home/<name> or macOS's /Users/<name>, not inside a longer path or a URL.
  ('(?<![\w./~:-])/(?:home|Users)/(?!' + $neutralNames + ')(?!' + $placeholderLead + ')[A-Za-z0-9._-]+'),
  # The workspace folder at a drive's root, in every spelling a tool prints it.
  '(?i)(?<![A-Za-z0-9])[A-Za-z]:[\\/]+workspaces?(?![A-Za-z0-9_-])',
  '(?i)(?<![\w./~-])/(?:mnt/)?[a-z]/workspaces?(?![A-Za-z0-9_-])',
  # An absolute path into a harness worktree, wherever its checkout is.
  '(?i)(?:(?<![A-Za-z0-9])[A-Za-z]:[\\/]|(?<![\w.~-])/)[^\s''"`<>|]*?[\\/]\.claude[\\/]+worktrees[\\/]+(?:agent-a?[0-9a-f]{8,}|slot-\d+)'
)
$machinePathAny = '(?:' + ($machinePathRules -join ')|(?:') + ')'
$machineMarker = 'engine-lint:\s*allow-machine-path\b'
$machineMessage = 'a path of this machine (a user''s profile, the workspace folder, a worktree) is never written into the repository; name a folder beside the checkout by its name, a command''s by $env:ENGINE_LOCAL_ROOT, a test''s sample by a neutral path, or mark the line with its reason, see docs/ci/machine-paths.md'
$machineExemptRel = 'tools/machine-path-exemptions.txt'
$machineExempt = @{}
$machineExemptPath = Join-Path $Root $machineExemptRel
if (Test-Path -LiteralPath $machineExemptPath) {
  $exemptLines = @(Get-Content -LiteralPath $machineExemptPath)
  for ($i = 0; $i -lt $exemptLines.Count; $i++) {
    $line = $exemptLines[$i]
    if ($line -match '^\s*(#|$)') { continue }
    if ($line -match '^\s*([^:\s]+)\s*:\s*(\S.*)$') {
      $machineExempt[$Matches[1]] = $i + 1
    } else {
      $violations.Add(("{0}:{1}: [machine-path] an exemption is ""<file>: <reason>"", and the reason says why the file has to name the path`n    {2}" -f $machineExemptRel, ($i + 1), $line.Trim()))
    }
  }
}
# The files git tracks, and only those: what is ignored (a fetched pack, a derived-data root, a
# scratch file) never reaches the repository, so it is not this rule's. A tree that is no checkout —
# the Linux container's copy, synced without .git — skips the rule and says so; the Windows run and
# CI's checkouts read the same files.
$tracked = $null
if (Test-Path -LiteralPath (Join-Path $Root '.git')) {
  $listed = @(& git -C $Root ls-files -z 2>$null)
  if ($LASTEXITCODE -eq 0) { $tracked = @(($listed -join '') -split "`0" | Where-Object { $_ }) }
}
if ($null -eq $tracked) {
  Write-Host "lint: machine-path skipped: $Root is not a git checkout, and the rule reads the files git tracks"
  $tracked = @()
  $machineExempt = @{}
}
$machineRegex = [regex]::new($machinePathAny, [Text.RegularExpressions.RegexOptions]'IgnoreCase, CultureInvariant, Compiled')
$machineFound = @{}
foreach ($rel in $tracked) {
  $full = Join-Path $Root $rel
  if (-not [IO.File]::Exists($full)) { continue }
  $text = [IO.File]::ReadAllText($full)
  if ($text.IndexOf([char]0, 0, [Math]::Min($text.Length, 8000)) -ge 0) { continue }
  $scanned++
  if (-not $machineRegex.IsMatch($text)) { continue }
  $lines = $text -split "`r?`n"
  for ($i = 0; $i -lt $lines.Count; $i++) {
    $line = $lines[$i]
    if (-not $machineRegex.IsMatch($line)) { continue }
    $machineFound[$rel] = $true
    if ($machineExempt.ContainsKey($rel)) { continue }
    if ($line -match ($machineMarker + '\s+\S')) { continue }
    $violations.Add(("{0}:{1}: [machine-path] {2}`n    {3}" -f $rel, ($i + 1), $machineMessage, $line.Trim()))
  }
}
# `control-char` (roadmap T374). No tracked text file holds a control character but a tab and a
# line's end: a byte under 0x20 other than a tab, a line feed and a carriage return before a line
# feed, or 0x7F. A compiler does not mind one, but a diff, a search and a reader each see different
# text; the ones found (W158's two form feeds, and three more like them) were a code span's opening
# mark and the letter after it read as an escape by the PowerShell string that wrote the line
# (`f is a form feed, `v a vertical tab). The same files as `machine-path` (the tracked ones that
# are not binary). A file that means one says so anywhere in it with
# `engine-lint: allow-control-char <reason>`, the reason required.
$controlRegex = [regex]::new('[\x00-\x08\x0B\x0C\x0E-\x1F\x7F]|\r(?!\n)', [Text.RegularExpressions.RegexOptions]'CultureInvariant, Compiled')
$controlMarker = [regex]::new('engine-lint:[ \t]*allow-control-char[ \t]+\S', [Text.RegularExpressions.RegexOptions]'CultureInvariant')
foreach ($rel in $tracked) {
  $full = Join-Path $Root $rel
  if (-not [IO.File]::Exists($full)) { continue }
  $text = [IO.File]::ReadAllText($full)
  if ($text.IndexOf([char]0, 0, [Math]::Min($text.Length, 8000)) -ge 0) { continue }
  $found = $controlRegex.Match($text)
  if (-not $found.Success -or $controlMarker.IsMatch($text)) { continue }
  for (; $found.Success; $found = $found.NextMatch()) {
    $before = $text.Substring(0, $found.Index)
    $lineNo = ([regex]::Matches($before, "`n")).Count + 1
    $start = $before.LastIndexOf("`n") + 1
    $end = $text.IndexOf("`n", $found.Index); if ($end -lt 0) { $end = $text.Length }
    $shown = $text.Substring($start, $end - $start) -replace '[\x00-\x1F\x7F]', { '<0x{0:X2}>' -f [int][char]$_.Value }
    $violations.Add(("{0}:{1}: [control-char] 0x{2:X2} in a text file, where only a tab and a line's end are written; it is most often a PowerShell escape (``f, ``v, ``r) that ate a code span's mark and a letter: write the line with an editor, or mark a file that means one with engine-lint: allow-control-char <reason>`n    {3}" -f $rel, $lineNo, [int][char]$found.Value[0], $shown.Trim()))
  }
}
foreach ($rel in $machineExempt.Keys) {
  if ($tracked -notcontains $rel) {
    $violations.Add("${machineExemptRel}:$($machineExempt[$rel]): [machine-path] $rel is not a file of the tree; remove the line")
  } elseif (-not $machineFound.ContainsKey($rel)) {
    $violations.Add("${machineExemptRel}:$($machineExempt[$rel]): [machine-path] $rel names no path of this machine now; remove its exemption in the same change")
  }
}
# `shell-html-sink` (engine_shell.md, "What another client's content cannot do"; roadmap A50). The
# shell draws strings other clients wrote (a record's name, an actor's, and with the review queue a
# summary, a note, a report), so every one of them reaches the page as a text node, never as
# markup: no module of apps/engine_shell/ names an HTML sink, evaluates a string, gives a timer a
# string or imports anything but a literal, and its HTML holds no inline script, style or handler.
# The listener's content security policy (Trusted Types included) makes the browser throw on what
# this misses; the lint says so at the commit, with the line, instead of at the page's run. Comments
# are not read: a block comment and an HTML comment are blanked with their line breaks kept, and a
# `//` comment is dropped, so a string holding `//` hides the rest of its line (a missed report,
# never a false one). The marker exists for a stated exception; the exemptions are zero.
$shellRel = 'apps/engine_shell'
$shellDir = Join-Path $Root $shellRel
$shellScriptSinks = '\b(innerHTML|outerHTML|insertAdjacentHTML|createContextualFragment|parseFromString|setHTMLUnsafe|parseHTMLUnsafe|srcdoc)\b|\bdocument\s*\.\s*write(ln)?\b|\beval\s*\(|\bFunction\s*\(|\bset(Timeout|Interval)\s*\(\s*["''`]|\bimport\s*\(\s*(?![\s"''])'
$shellPageSinks = '<script\b(?![^>]*\bsrc\s*=)|<style\b|\son[a-z]+\s*=|\sstyle\s*=|javascript:'
$shellSinkMessage = 'the shell puts other clients'' text on the page as text: no HTML sink (innerHTML, outerHTML, insertAdjacentHTML, document.write, createContextualFragment, parseFromString, srcdoc), no eval or Function, no timer given a string, no import() of anything but a literal, and in its HTML no inline script, style or handler; build nodes with dom.js''s h() and set text, see docs/subsystems/engine_shell.md "What another client''s content cannot do"'
if (Test-Path -LiteralPath $shellDir) {
  $blank = { param($m) $m.Value -replace '[^\n]', '' }
  $shellFiles = Get-ChildItem -LiteralPath $shellDir -Recurse -File |
    Where-Object { $_.Extension -in @('.js', '.mjs', '.html', '.htm') }
  foreach ($file in $shellFiles) {
    $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
    $scanned++
    $raw = (Get-Content -LiteralPath $file.FullName -Raw) -replace "`r`n", "`n"
    if ($null -eq $raw) { continue }
    $lines = $raw -split "`n"
    if ((($lines | Select-Object -First 5) -join "`n") -match 'engine-lint:\s*allow-html-sink') { continue }
    $isPage = $file.Extension -in @('.html', '.htm')
    $code = if ($isPage) {
      [regex]::Replace($raw, '(?s)<!--.*?-->', $blank)
    } else {
      [regex]::Replace($raw, '(?s)/\*.*?\*/', $blank)
    }
    $codeLines = $code -split "`n"
    for ($i = 0; $i -lt $codeLines.Count; $i++) {
      $text = if ($isPage) { $codeLines[$i] } else { $codeLines[$i] -replace '//.*$', '' }
      $hit = ($text -match $shellScriptSinks) -or ($isPage -and $text -match $shellPageSinks)
      if ($hit -and $lines[$i] -notmatch 'engine-lint:\s*allow-html-sink') {
        $violations.Add(("{0}:{1}: [shell-html-sink] {2}`n    {3}" -f $rel, ($i + 1), $shellSinkMessage, $lines[$i].Trim()))
      }
    }
  }
}

# `person-flag` (AGENTS.md, the agents' rule beside the view-policy one; engine_shell.md, "Who the
# person at the editor is"; roadmap A52). engine-editor started with `--person` gives its own web
# view a seat, the one connection that closes a review item raised for a person, and the owner
# decided on 2026-11-18 that a close asks for no system sign-in. So against a program that drives
# the desktop, what protects a person's decision is the rule that an agent never starts the editor
# with a seat on a document outside a test's scratch directory and never operates its queue, and
# the record of how each item was closed. What a lint can hold is what is committed and an agent
# may run: a script, a batch file, a CI workflow, a CMake test definition, a launch configuration.
# A file of that set that starts engine-editor (names it outside a comment) passes `--person` or
# `--person-role` on no line outside a comment — the file and not the line, because a script builds
# its argument list a line or more away from the program it starts. A test's C++ that starts the
# editor on a document under its own scratch root is not in the set: the editor itself refuses
# `--person` with its test page anywhere else (A53). Comments of the file's own kind are not read
# (`<# #>` and `#`, CMake's `#[[ ]]`, a batch file's `rem` and `::`, a launch file's `//` line), so
# a `#` inside a string hides the rest of its line: a missed report, never a false one. The lint's
# own two files name the flag to define and test the rule and start nothing. The marker opts one
# line out and says why; there is no use of it, and the tests hold that too.
$personOwn = @('tools/lint.ps1', 'tools/lint.Tests.ps1')
$personEditor = 'engine[-_]editor'
$personFlag = '(?<![\w-])--person(-role)?(?![\w-])'
$personMarker = 'engine-lint:\s*allow-person-flag\b(.*)$'
$personScripts = @('.ps1', '.psm1', '.cmd', '.bat', '.sh', '.yml', '.yaml', '.cmake')
$personLaunch = @('launch.json', 'tasks.json')
$personMessage = 'an agent never starts engine-editor with --person on a document outside a test''s scratch directory, and a committed script or launch configuration is one an agent may run: a review item for a person is closed by a person, at an editor they started (AGENTS.md; docs/subsystems/engine_shell.md "Who the person at the editor is")'
$personBlank = { param($m) $m.Value -replace '[^\n]', '' }
$personFiles = New-Object System.Collections.Generic.List[System.IO.FileInfo]
$isPersonFile = { param($f) $f.Extension -in $personScripts -or $f.Name -eq 'CMakeLists.txt' -or $f.Name -in $personLaunch }
foreach ($r in @('tools', '.github', 'templates', 'cmake') + $engineRoots) {
  $d = Join-Path $Root $r
  if (Test-Path -LiteralPath $d) {
    Get-ChildItem -LiteralPath $d -Recurse -File | Where-Object { & $isPersonFile $_ } | ForEach-Object { $personFiles.Add($_) }
  }
}
# The root's own scripts and CMakeLists.txt, and the launch configurations of the editors and
# harnesses that read one from the root (never the harness's worktrees under .claude/).
Get-ChildItem -LiteralPath $Root -File | Where-Object { & $isPersonFile $_ } | ForEach-Object { $personFiles.Add($_) }
foreach ($d in @('.claude', '.vscode')) {
  $p = Join-Path $Root $d
  if (Test-Path -LiteralPath $p) {
    Get-ChildItem -LiteralPath $p -File | Where-Object { $_.Name -in $personLaunch } | ForEach-Object { $personFiles.Add($_) }
  }
}
foreach ($file in $personFiles) {
  $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
  if ($rel -match '(^|/)(third_party|build|_deps|node_modules)/' -or $rel -in $personOwn) { continue }
  $scanned++
  $raw = Get-Content -LiteralPath $file.FullName -Raw
  if ([string]::IsNullOrEmpty($raw)) { continue }
  $raw = $raw -replace "`r`n", "`n"
  $lines = $raw -split "`n"
  $code = $raw
  if ($file.Extension -in @('.ps1', '.psm1')) { $code = [regex]::Replace($code, '(?s)<#.*?#>', $personBlank) }
  if ($file.Name -eq 'CMakeLists.txt' -or $file.Extension -eq '.cmake') { $code = [regex]::Replace($code, '(?s)#\[(=*)\[.*?\]\1\]', $personBlank) }
  $codeLines = @(foreach ($line in ($code -split "`n")) {
    if ($file.Extension -in @('.cmd', '.bat')) { if ($line -match '^\s*@?(rem\b|::)') { '' } else { $line } }
    elseif ($file.Extension -eq '.json') { if ($line -match '^\s*//') { '' } else { $line } }
    else { $line -replace '#.*$', '' }
  })
  if (-not (($codeLines -join "`n") -match $personEditor)) { continue }
  for ($i = 0; $i -lt $codeLines.Count; $i++) {
    if ($codeLines[$i] -notmatch $personFlag) { continue }
    if ($lines[$i] -match $personMarker) {
      if ($Matches[1].Trim() -eq '') {
        $violations.Add(("{0}:{1}: [person-flag] an allow-person-flag marker says why: engine-lint: allow-person-flag <reason>`n    {2}" -f $rel, ($i + 1), $lines[$i].Trim()))
      }
      continue
    }
    $violations.Add(("{0}:{1}: [person-flag] {2}`n    {3}" -f $rel, ($i + 1), $personMessage, $lines[$i].Trim()))
  }
}

# `culture-format` (docs/ci/tool-output.md; roadmap T261). A tool prints one text on every machine:
# `-f`, `[string]::Format` and `ToString(<format>)` format by the thread's culture, and pwsh in a
# Linux container runs the invariant one, where `{0:P1}` prints `55.6 %` and Windows' en-* prints
# `55.6%` (batch 81's first gate: 15 checks of `tools.gpu_pass_metrics` red in three Linux legs and
# green on Windows). The two standard numeric formats whose text differs between those two cultures
# are the percent (`P`) and the currency (`C`: the generic currency sign against `$`), so every PowerShell script
# and module under tools/, tests included, is held to naming neither, in a composite item
# (`{0:P1}`, `{1,8:C}`) or a `ToString('P…')`: a share is `{0:F1}%` of a hundred times the
# fraction. `p` is the same percent; a lower-case `c` is not reported, because on a TimeSpan it is
# the constant format, the one that is invariant. Comments are not read (`<# #>` blanked with its
# line breaks kept, `#` to the line's end dropped), so a `#` inside a string hides the rest of its
# line: a missed report, never a false one. The marker opts one line out and says why; the lint's own
# two files name the formats to define and test the rule.
$cultureOwn = @('tools/lint.ps1', 'tools/lint.Tests.ps1')
$cultureFormat = '\{\s*\d+\s*(,\s*-?\d+\s*)?:\s*[PpC]\d*\s*\}|\.ToString\(\s*[''"][PpC]\d*[''"]'
$cultureMarker = 'engine-lint:\s*allow-culture-format\b(.*)$'
$cultureMessage = 'a P (percent) or C (currency) format prints by the thread''s culture, and the invariant one a Linux container runs prints `55.6 %` where Windows'' en-* prints `55.6%`: write a share as {0:F1}% of a hundred times the fraction, or mark the line with engine-lint: allow-culture-format <reason>; see docs/ci/tool-output.md'
$cultureBlank = { param($m) $m.Value -replace '[^\n]', '' }
$toolsDir = Join-Path $Root 'tools'
if (Test-Path -LiteralPath $toolsDir) {
  $cultureFiles = Get-ChildItem -LiteralPath $toolsDir -Recurse -File |
    Where-Object { $_.Extension -in @('.ps1', '.psm1') -and $_.FullName -notmatch '[\\/](third_party|build|_deps|node_modules)[\\/]' }
  foreach ($file in $cultureFiles) {
    $rel = ([IO.Path]::GetRelativePath($Root, $file.FullName)) -replace '\\', '/'
    if ($rel -in $cultureOwn) { continue }
    $scanned++
    $raw = Get-Content -LiteralPath $file.FullName -Raw
    if ([string]::IsNullOrEmpty($raw)) { continue }
    $raw = $raw -replace "`r`n", "`n"
    $lines = $raw -split "`n"
    $codeLines = ([regex]::Replace($raw, '(?s)<#.*?#>', $cultureBlank)) -split "`n"
    for ($i = 0; $i -lt $codeLines.Count; $i++) {
      if (($codeLines[$i] -replace '#.*$', '') -cnotmatch $cultureFormat) { continue }
      if ($lines[$i] -match $cultureMarker) {
        if ($Matches[1].Trim() -eq '') {
          $violations.Add(("{0}:{1}: [culture-format] an allow-culture-format marker says why: engine-lint: allow-culture-format <reason>`n    {2}" -f $rel, ($i + 1), $lines[$i].Trim()))
        }
        continue
      }
      $violations.Add(("{0}:{1}: [culture-format] {2}`n    {3}" -f $rel, ($i + 1), $cultureMessage, $lines[$i].Trim()))
    }
  }
}

# A Pending list must not rot (roadmap T248, T15; the exemption lists hold the same line). An
# entry whose file is there and in which its rule finds nothing any more is refused: the file was
# mended, and the entry would hide its next fault. An entry whose file is gone is refused too, but
# only on the repository the lists are written for (the default root): a tree under -Root (the
# fixtures tools/lint.Tests.ps1 builds) holds none of the listed files, and a missing file there
# says nothing about the list.
$ownRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..')).TrimEnd('\', '/')
$checkGone = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/') -eq $ownRoot
foreach ($rule in @($rules) + @($profileRule)) {
  foreach ($entry in @($rule.Pending)) {
    if (-not $entry -or $pendingHits.ContainsKey("$($rule.Name)|$entry")) { continue }
    $there = Test-Path -LiteralPath (Join-Path $Root $entry)
    if ($there) {
      $violations.Add(("{0}: [{1}] is on the rule's Pending list and the rule finds nothing in it any more: take it off the list in tools/lint.ps1" -f $entry, $rule.Name))
    } elseif ($checkGone) {
      $violations.Add(("{0}: [{1}] is on the rule's Pending list and is not in the tree: take it off the list in tools/lint.ps1" -f $entry, $rule.Name))
    }
  }
}

if ($pending.Count -gt 0) {
  Write-Host "lint: $($pending.Count) known violation(s) on a rule's Pending list (not a failure)" -ForegroundColor Yellow
  $pending | ForEach-Object { Write-Host $_ }
}

if ($violations.Count -gt 0) {
  Write-Host "lint: $($violations.Count) violation(s) in $scanned file(s)" -ForegroundColor Red
  $violations | ForEach-Object { Write-Host $_ }
  exit 1
}

Write-Host "lint: OK ($scanned source files scanned)"
exit 0
