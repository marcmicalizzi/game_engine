#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Build and test the engine on a remote Linux machine over SSH, from a Windows checkout.

.DESCRIPTION
  tools/remote-build.ps1 -Host <ssh alias> [-Preset <name>] [-Test [-Filter <regex>] [-Repeat <n>]]
                         [-Jobs <n>] [-Clean] [-Fetch <dir>] [-Sync:$false] [-DryRun]
  tools/remote-build.ps1 -Host <ssh alias> -Prune [-Stale [-KeepUnknown]] [-WhatIf]

  The third way to build Linux here, beside the hosted runner and `tools/linux-build.ps1`'s
  container, and the only one that is a **real machine**: a named CPU, a real kernel, the
  distribution's own compilers, and — once its driver is back — a GPU. It exists because the
  container answers "does this compile under Clang 18 and GCC 13" and cannot answer "does this
  run on a Sandy Bridge Xeon built by GCC 14 and clang 22". docs/ci/remote-linux.md is the long
  form, including the rules that apply to the machine this is pointed at.

    -Host       an alias in this machine's SSH config, e.g. `titanxp`. Required. Key-only auth:
                this script never prompts and never handles a password. An alias is a name:
                letters, digits and . _ @ : / [ ] -, beginning with a letter, a digit or _ (ssh
                would read a leading dash as an option).
    -Preset     a visible `linux-` configure preset of CMakePresets.json; any other name is refused
                in one line before anything is sent. Default `linux-server` — GCC, RelWithDebInfo,
                x86-64-v2, ENGINE_WINDOW_BACKENDS=none, which is what a headless v2 server is.
    -Test       run CTest after the build.
    -Filter     with -Test: a regex on test names, passed to `ctest -R` as one argument holding
                anything but NUL. It is written into the remote script as one single-quoted sh
                word, every quote in it escaped, so no character of it is read as shell
                (docs/ci/remote-linux.md, "How the filter reaches CTest").
    -Repeat     with -Test: run each selected test up to <n> times, stopping at its first failure
                (CTest's --repeat until-fail:<n>). A whole number from 1 to 9999.
    -Jobs       parallel compile jobs. Default: the remote machine's own `nproc`. The shaders, built
                first, take at most this many and no more than the server's free memory over the
                one-compile ceiling (docs/ci/remote-linux.md, "The shaders build first").
    -Clean      delete the remote build directory for this preset first. The downloaded
                dependencies live outside it and survive, so this costs a compile, not a download.
    -Fetch      a local directory to copy the run's artefacts into: the CTest log (which carries
                every test binary's own output), the failed-test list, and the `gpu.adapters`
                report taken on the remote machine.
    -Sync:$false  build what is already on the remote machine.
    -DryRun     print the script the build's one connection would run, and connect to nothing:
                no reach, no sync, no build. The jobs are the shell's own $(nproc) unless -Jobs.
    -Prune      remove this checkout's tree on the server (~/game_engine-remote/<id>, about 2 GB
                with its build and dependencies) and say what it held, then exit. Run it once you
                are done with the server; nothing else removes a tree. The compiler cache stays.
    -Stale      with -Prune: sweep the server instead — every tree whose checkout is gone from
                this machine's disk, or that nothing names (no checkout.txt marker, and its id is
                no checkout on disk), one line per tree with its size and why, and the total. A
                tree touched in the last hour and one another machine's checkout wrote are kept.
                tools/lib/RemoteTrees.psm1 has the rule; docs/ci/remote-linux.md, "Trees that
                outlive their checkout", why.
    -KeepUnknown  with -Stale: keep the trees nothing names.
    -WhatIf     with -Prune: print the same lines and remove nothing. Run it first.
    -ReachSeconds  how long one attempt to reach the server may take before ssh is stopped.
                Default 60: a connection here costs 10.6 s and the command none.
    -ReachAttempts  attempts before giving up. Default 3, ten and twenty seconds apart.

  Every connection carries a keepalive (ServerAliveInterval=15, ServerAliveCountMax=4), so a server
  that goes silent is given up after a minute whatever the connection was doing, and the reach
  step is bounded as a process besides; a server that cannot be reached exits 69 with one line
  (docs/ci/remote-linux.md, "A server that answers and then says nothing").

  Every compile goes through the server's ccache (~/game_engine-ccache, 30 GB, shared by every
  checkout's tree there), and the build prints two lines of cache statistics. ENGINE_CCACHE=0
  compiles everything for that run (docs/ci/remote-linux.md, "The compiler cache").

  Exit status is the build's, or the tests' when -Test is given.

.NOTES
  **The sync, and why it is tar and not rsync.** Git for Windows ships `ssh`, `scp` and GNU `tar`;
  it does not ship `rsync`, and rsync needs a binary at *both* ends. So the working tree — tracked
  files plus untracked ones git is not ignoring, which is what makes uncommitted work testable —
  is listed by `git ls-files`, packed by `tar`, copied by `scp` and unpacked by the remote `tar`.
  That sends everything every time. At this tree's size (629 files, 8.4 MB) a full resend measures
  a second or two over the LAN, against the fraction of one an incremental rsync would take — a
  second, set against a dependency this machine would otherwise have to grow. Revisit it if the
  tree gains large binaries; `content/samples/` and `ddc/` are already git-ignored and never
  travel. A tarball rather than a pipe because **PowerShell has no input redirection**: there is
  no `cmd < file` in PowerShell 7, and routing one through `cmd.exe` to save a temporary file
  would put three quoting dialects in one line.

  **Deleting what vanished** is the half tar cannot do. The same file list goes across as a
  manifest and the remote removes every file under the tree that is not in it — `build/` excepted,
  since that is where its own output lives. Without it a file renamed on Windows would leave its
  old copy behind, still compiling, for as long as the remote directory lives.

  **Everything the remote runs is POSIX sh.** That machine has no PowerShell and is not going to
  get one, which is also why five CTest tests do not exist there; docs/ci/remote-linux.md lists
  them.
#>
# SupportsShouldProcess for -WhatIf, which only -Prune honours; a build refuses it.
[CmdletBinding(SupportsShouldProcess)]
param(
  # `Host` cannot be a PowerShell variable name — $Host is an automatic, read-only, AllScope
  # variable and a parameter of that name fails at bind time — so the switch the caller types is
  # an alias onto a variable that is allowed to exist.
  [Parameter(Mandatory = $true)]
  [Alias('Host')]
  [string]$Server,
  [string]$Preset = 'linux-server',
  [switch]$Test,
  [string]$Filter,
  # Taken as text and held to digits below, so that 2.5 or 3x is refused in one line rather than
  # rounded or bound as a PowerShell error.
  [string]$Repeat = '',
  [int]$Jobs = 0,
  [switch]$Clean,
  [string]$Fetch,
  [switch]$Sync = $true,
  [switch]$Prune,
  [switch]$Stale,
  [switch]$KeepUnknown,
  [switch]$DryRun,
  [ValidateRange(1, 3600)][int]$ReachSeconds = 60,
  [ValidateRange(1, 10)][int]$ReachAttempts = 3
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
# The remote script reaches ssh as one argument, quotes and backslashes escaped for the Windows
# command line, which ssh's own parser reads back; a caller's session set to 'Legacy' would hand it
# a script holding a double quote garbled or split. A red remote status stays an exit code.
$PSNativeCommandArgumentPassing = 'Standard'
$PSNativeCommandUseErrorActionPreference = $false

$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Import-Module (Join-Path $PSScriptRoot 'lib/RemoteSsh.psm1') -Force
# BatchMode, ConnectTimeout and the keepalive, on every ssh and scp this script runs. ConnectTimeout
# alone left three rows' runs at "reaching titanxp" for hours (tools/lib/RemoteSsh.psm1 says why).
$SshOpts = Get-RemoteSshOptions
$script:RemoteCpus = 0

function Write-Step([string]$text) { Write-Host "== $text" -ForegroundColor Cyan }

function Get-ShortHash([string]$text) {
  $bytes = [System.Text.Encoding]::UTF8.GetBytes($text)
  $sha = [System.Security.Cryptography.SHA256]::Create()
  try { return ([System.BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '').ToLowerInvariant().Substring(0, 12) }
  finally { $sha.Dispose() }
}

# One remote directory per local checkout, keyed by its path, for the reason `linux-build.ps1`
# gives its volumes one per checkout: every agent worktree is a different tree, and two of them
# sharing a build directory would each be rebuilding the other's source. The paths are written
# **unquoted or in double quotes** on the remote side so its shell expands $HOME; single quotes
# would send the four characters `$HOME`.
#
# There are two spellings of the same directory and both are needed. `$RemoteRoot` carries
# `$HOME` and is only ever used inside an ssh command, where a shell expands it. **scp does not
# run a shell**: since OpenSSH moved scp onto the SFTP protocol, `host:$HOME/x` is a literal
# path with a dollar sign in it and the copy fails with "No such file or directory". SFTP starts
# in the home directory, so scp gets the relative spelling instead.
$CheckoutId = Get-ShortHash $Root.ToLowerInvariant()
$RemoteRel = "game_engine-remote/$CheckoutId"
$RemoteRoot = '$HOME/' + $RemoteRel
$RemoteSrc = "$RemoteRoot/src"
$RemoteDeps = "$RemoteRoot/deps"

# The compiler cache on the server, shared by every checkout's tree there (docs/ci/remote-linux.md,
# "The compiler cache"). Its own directory in the build account's home rather than ccache's default
# (~/.cache/ccache, 5 GB), so its limit is the containers' 30 GB and nothing else's results evict it.
# base_dir is the parent of every checkout's directory: each compile runs in
# <checkout>/src/build/<preset> and names its sources, includes and dependencies by absolute paths
# under <checkout>, so rewritten relative to the build directory they are the same text in every
# checkout. hash_dir off because linux-server is RelWithDebInfo, and with -g ccache otherwise hashes
# the build directory GCC records as the compilation directory: every checkout would miss. The
# price is the Windows half's: a cached object's debug information names the checkout that compiled
# it first, which on a machine nobody debugs on costs nothing.
$RemoteCcacheDir = '$HOME/game_engine-ccache'
$RemoteCcacheBase = '$HOME/game_engine-remote'
$NoCcache = $env:ENGINE_CCACHE -eq '0'
Import-Module (Join-Path $PSScriptRoot 'lib/LinuxVolumes.psm1') -Force -Function Get-CcacheReportScript, Get-CcacheMaxSize,
  ConvertFrom-WorktreePorcelain, ConvertTo-CheckoutRoot, Format-DockerSize, Get-LinuxPresetNames
Import-Module (Join-Path $PSScriptRoot 'lib/RemoteTrees.psm1') -Force

# ssh, with the output left on the caller's streams and the status in $LASTEXITCODE. It is never
# wrapped in a function that returns the status, because a PowerShell function returns its whole
# output stream and the build log would go with it.
function Invoke-Remote([string]$script) {
  $sshArgs = $SshOpts + @($Server, $script)
  & ssh @sshArgs
}

function Test-Reachable {
  Write-Step "reaching $Server"
  # That machine reboots without warning while its GPU driver is being rebuilt, so this is a short
  # retry rather than one attempt, and its failure message says so — an unreachable host is a fact
  # about the machine, never a verdict on the tree.
  #
  # It also reads `nproc` here rather than in a connection of its own, because **a connection to
  # this host costs ten and a half seconds before a byte of work happens**. See Get-RemoteJobs.
  #
  # Each attempt is bounded as a process as well as by ssh's own options: past -ReachSeconds the ssh
  # is stopped and the attempt counts as one that found nobody, because a server that answers its
  # keepalives and never runs the command is bounded by nothing ssh has.
  $ssh = (Get-Command ssh -CommandType Application | Select-Object -First 1).Source
  $why = ''
  for ($attempt = 1; $attempt -le $ReachAttempts; ++$attempt) {
    $r = Invoke-BoundedProcess -FilePath $ssh -Arguments ($SshOpts + @($Server, 'uname -sr; nproc; uptime')) -Seconds $ReachSeconds
    if (-not $r.TimedOut -and $r.ExitCode -eq 0) {
      foreach ($line in $r.Output) { Write-Host "   $line" }
      if ($r.Output.Count -ge 2 -and $r.Output[1] -match '^\s*(\d+)\s*$') {
        $script:RemoteCpus = [int]$Matches[1]
      }
      return
    }
    $why = if ($r.TimedOut) { "no answer within $ReachSeconds s; ssh stopped" }
           else { "ssh exit $($r.ExitCode)$(if ($r.Errors.Count) { ': ' + $r.Errors[-1] })" }
    Write-Host "   not reachable (attempt $attempt of $ReachAttempts): $why" -ForegroundColor Yellow
    if ($attempt -lt $ReachAttempts) {
      $wait = 10 * $attempt
      Write-Host "   retrying in ${wait}s" -ForegroundColor Yellow
      Start-Sleep -Seconds $wait
    }
  }
  # One line and exit 69 (EX_UNAVAILABLE), not a PowerShell error record: a caller that waits on
  # this script reads a fact about the machine, never a verdict on the tree.
  [Console]::Error.WriteLine("remote-build: $Server is not reachable over SSH after $ReachAttempts attempt(s) ($why). It reboots on its own while its GPU driver is being rebuilt, so try again before treating this as a build failure; ``ssh $Server uptime`` by hand says which it is.")
  exit 69
}

function Invoke-SyncTree {
  Write-Step "syncing the working tree to ${Server}:$RemoteSrc"
  $started = [DateTime]::UtcNow
  $listPath = [System.IO.Path]::GetTempFileName()
  $manifestPath = [System.IO.Path]::GetTempFileName()
  $execPath = [System.IO.Path]::GetTempFileName()
  $tarPath = [System.IO.Path]::GetTempFileName()
  $megabytes = 0.0
  try {
    # Tracked files plus untracked-and-not-ignored ones: uncommitted work is the whole reason this
    # script exists rather than "push a branch and build it there".
    & git -C $Root ls-files -z --cached --others --exclude-standard > $listPath
    if ($LASTEXITCODE -ne 0) { throw "git ls-files failed ($LASTEXITCODE)" }

    $listBytes = [System.IO.File]::ReadAllBytes($listPath)
    $names = [System.Text.Encoding]::UTF8.GetString($listBytes).TrimEnd("`0") -split "`0"
    # The harness keeps per-session settings and every agent's git worktree under .claude/; they are
    # untracked, not ignored, and not part of the tree to build. Worse, a live agent worktree changes
    # while tar reads it ("file changed as we read it", exit 1), which is how a gate on 2026-09-23
    # never built anything. So .claude/ never goes across, and the list tar reads is rewritten.
    $names = @($names | Where-Object { $_ -ne '' -and $_ -notmatch '^\.claude(/|$)' })
    [System.IO.File]::WriteAllBytes($listPath, [System.Text.Encoding]::UTF8.GetBytes(($names -join "`0") + "`0"))
    if ($names.Count -eq 0 -or ($names.Count -eq 1 -and $names[0] -eq '')) {
      throw "git listed no files under $Root; is this a checkout?"
    }
    # The manifest is newline-separated so the remote's `sort` and `comm` can read it. A path
    # containing a newline would corrupt that silently and the wrong file would be deleted, so it
    # is refused instead. Git has never produced one here; a deletion is not the way to find out
    # that it can.
    foreach ($n in $names) {
      if ($n -match "[`r`n]") { throw "the path '$n' contains a newline; the manifest cannot represent it" }
    }
    [System.IO.File]::WriteAllText($manifestPath, (($names -join "`n") + "`n"))

    # **The executable bit does not survive the trip, and the CTest suite notices.** NTFS has no
    # mode bits, so git keeps them in its index and a `tar` built from the Windows working tree
    # records 0644 for everything. `tools/docs-gate.sh` is then extracted non-executable, and
    # `tools.docs_gate` — the one bash test that a machine with no pwsh still registers — fails
    # eighteen times with `Permission denied` and exit 126. The container never showed it because
    # Docker's bind mount of a Windows path reports everything as 0777.
    #
    # So the modes come from the one place that has them: `git ls-files -s`, whose first column is
    # 100755 for an executable blob. Five files in this tree. An *untracked* file has no index
    # entry and therefore arrives 0644 — acceptable, because a new script is committed before
    # anybody depends on it running here, and the alternative is guessing from a shebang.
    $staged = & git -C $Root ls-files -s
    if ($LASTEXITCODE -ne 0) { throw "git ls-files -s failed ($LASTEXITCODE)" }
    $executables = @()
    foreach ($line in $staged) {
      if ($line -match '^100755 [0-9a-f]+ \d+\t(.+)$') { $executables += $Matches[1] }
    }
    [System.IO.File]::WriteAllText($execPath, (($executables -join "`n") + "`n"))

    # **There are two tars on a Windows box and they disagree about drive letters.** Windows 11
    # ships bsdtar as C:\Windows\System32\tar.exe and it comes first on PATH in PowerShell; Git
    # for Windows ships GNU tar, which is what Git Bash finds. GNU tar reads `C:\Users\...` as the
    # host `C` and a path after the colon — its remote-archive heuristic — and needs
    # `--force-local` to be told otherwise, which bsdtar does not accept at all. So the flavour is
    # asked for rather than assumed. Everything else (`-c -f -C -T --null`) both understand.
    # `-C` precedes `-T` because tar applies options in the order it meets them.
    $tarFlavour = (& tar --version 2>&1 | Select-Object -First 1)
    $tarArgs = @()
    if ($tarFlavour -match 'GNU tar') { $tarArgs += '--force-local' }
    $tarArgs += @('-C', $Root, '--null', '-T', $listPath, '-c', '-f', $tarPath)
    & tar @tarArgs
    if ($LASTEXITCODE -ne 0) { throw "tar failed ($LASTEXITCODE); tar is '$tarFlavour'" }
    $megabytes = (Get-Item $tarPath).Length / 1MB

    # Into the home directory, not into $RemoteRel: the home directory always exists, so this
    # costs no `mkdir` connection of its own, and the unpack moves the three files into place.
    $scpArgs = $SshOpts + @('-q', $tarPath, $manifestPath, $execPath, "${Server}:")
    & scp @scpArgs
    if ($LASTEXITCODE -ne 0) { throw "scp of the tree failed ($LASTEXITCODE)" }

    $tarName = Split-Path -Leaf $tarPath
    $manifestName = Split-Path -Leaf $manifestPath
    $execName = Split-Path -Leaf $execPath
    # POSIX sh, because that is all the far side has. `comm -13` is "lines only in the second
    # file": the files that are there and should not be.
    #
    # A **single-quoted** here-string, with the three values substituted afterwards. A
    # double-quoted one would have PowerShell expand `$f` and `$(wc -l < ...)` before sh ever saw
    # them — and `<` is a reserved operator in PowerShell, so the script would not even parse.
    # Backslash is not PowerShell's escape character; this avoids needing one.
    $unpack = @'
set -e
mkdir -p "@ROOT@/src" "@ROOT@/deps"
cd "@ROOT@"
mv -f "$HOME/@MANIFEST@" src/.remote-manifest
mv -f "$HOME/@EXEC@" src/.remote-exec
# **Unpack beside the tree, then copy over only what changed.** `tar -x` restores each file's
# Windows mtime, and a source edited locally *while a remote build was compiling its previous
# version* is then older than the object built from the old text, so ninja never rebuilds it:
# on 2026-09-23 a warm-up build overlapped an edit and the next run linked a test against a
# stale library. A file whose bytes changed is copied with a fresh mtime, which is what make and
# ninja key on; an unchanged one keeps its old mtime, so nothing rebuilds for nothing. It is
# rsync's checksum rule, done with cmp because the far side has no rsync.
rm -rf .remote-incoming
mkdir .remote-incoming
tar -xf "$HOME/@TAR@" -C .remote-incoming
rm -f "$HOME/@TAR@"
(cd .remote-incoming && find . -type f -print) | while IFS= read -r f; do
  if [ -f "src/$f" ] && cmp -s ".remote-incoming/$f" "src/$f"; then continue; fi
  mkdir -p "src/$(dirname "$f")"
  cp -- ".remote-incoming/$f" "src/$f"
done
rm -rf .remote-incoming
cd src
while IFS= read -r f; do
  if [ -n "$f" ] && [ -f "$f" ]; then chmod +x -- "$f"; fi
done < .remote-exec
rm -f .remote-exec
LC_ALL=C sort -o .remote-manifest .remote-manifest
# **-prune, not -not -path.** `-not -path './build/*'` filters build/'s contents out of the
# *output* but find still walks all of it, and build/<preset> is a gigabyte of object files: the
# first version of this took 33 s a sync, almost all of it statting things it then discarded.
# -prune stops the descent. It costs a second.
find . -path ./build -prune -o -type f ! -name '.remote-*' -print | sed 's|^\./||' | LC_ALL=C sort > .remote-have
LC_ALL=C comm -13 .remote-manifest .remote-have > .remote-stale
while IFS= read -r f; do
  if [ -n "$f" ]; then rm -f -- "$f"; fi
done < .remote-stale
stale=$(wc -l < .remote-stale | tr -d " ")
kept=$(wc -l < .remote-manifest | tr -d " ")
find . -path ./build -prune -o -mindepth 1 -type d -empty -print | while IFS= read -r d; do
  rmdir -- "$d" 2>/dev/null || true
done
rm -f .remote-have .remote-stale
echo "   $kept files on the remote, $stale stale removed"
'@
    $unpack = $unpack.Replace('@ROOT@', $RemoteRoot).Replace('@MANIFEST@', $manifestName).Replace('@EXEC@', $execName).Replace('@TAR@', $tarName)
    Invoke-Remote $unpack
    if ($LASTEXITCODE -ne 0) { throw "the remote unpack failed ($LASTEXITCODE)" }
  } finally {
    Remove-Item -Force $listPath, $manifestPath, $execPath, $tarPath -ErrorAction SilentlyContinue
  }
  $elapsed = [DateTime]::UtcNow - $started
  Write-Host ("   {0:N1} MB in {1:N1}s" -f $megabytes, $elapsed.TotalSeconds)
}

# **Connections are the expensive part of this script, not bytes.** Measured against `titanxp`:
# `ssh host true` takes **10.6 s**, every time, from both the Windows OpenSSH client and Git for
# Windows' msys one — a ten-second timeout somewhere on the far side, and not this tree's business
# to fix on a machine we may not touch. Transfers are trivial beside it: 7.4 MB of tarball is a
# second. `ControlMaster` is the usual answer and **is not available here**: Windows OpenSSH does
# not implement multiplexing at all, and Git for Windows' msys ssh answers a `ControlPath` with
# `mux_client_request_session: read from master failed`.
#
# So the script spends connections like money. Reachability reads `nproc` on the way past; the
# three uploads go in one `scp`; unpacking, configuring, building, testing and the adapter report
# are one `ssh`; and `-Fetch` brings back a single tarball the remote built rather than four files.
# Four connections a run, five with -Fetch, against the eight a naive version used — a minute.
# The ceiling on one shader compile's measured peak (cmake/EngineShaderCosts.cmake), read from the
# tree being sent, so the shader step's job count and build.shader_pool name the same figure.
function Get-ShaderCeilingMb {
  $file = Join-Path $Root 'cmake/EngineShaderCosts.cmake'
  $m = Select-String -Path $file -Pattern '^\s*set\(ENGINE_SHADER_PEAK_CEILING_MB\s+(\d+)\)' | Select-Object -First 1
  if (-not $m) { throw "no ENGINE_SHADER_PEAK_CEILING_MB in $file" }
  return [int]$m.Matches[0].Groups[1].Value
}

# POSIX sh that sets $shader_jobs: free MiB (the first argument; MemAvailable on the server) over the
# ceiling, at least 1 and at most the build's jobs. A function of its arguments alone, so
# tools/linux-build.Tests.ps1 runs it with a free-memory figure of its own.
function Get-ShaderJobsScript([int]$CeilingMb, [string]$MaxJobs) {
  @(
    'shader_jobs() { j=$(( ${1:-0} / $2 )); if [ "$j" -lt 1 ]; then j=1; fi; if [ "$j" -gt "$3" ]; then j=$3; fi; echo "$j"; }'
    "shader_jobs=`$(shader_jobs `"`$(awk '/^MemAvailable:/ { print int(`$2 / 1024) }' /proc/meminfo)`" $CeilingMb $MaxJobs)"
    "echo `"shaders first: `$shader_jobs job(s), the free memory over the $CeilingMb MiB ceiling`""
  )
}

function Get-RemoteJobs {
  if ($Jobs -gt 0) { return $Jobs }
  if ($script:RemoteCpus -gt 0) { return $script:RemoteCpus }
  return 8
}

# --- run ---------------------------------------------------------------------------------------

# What is written into the remote script, or handed to ssh, is held to what it documents before
# anything is reached, synced or printed (docs/ci/remote-linux.md, "How the filter reaches CTest";
# roadmap T303). One line and exit 1; a rejected value is not echoed, since it may hold a newline.
function Stop-WithLine([string]$text) {
  [Console]::Error.WriteLine("remote-build: $text")
  exit 1
}
# A preset's name is written bare into the configure, build and test lines and `rm -rf "build/<name>"`,
# so it is held to a plain name first, as Get-PresetScript holds linux-build.ps1's, and then to the
# file's names: a name added to CMakePresets.json later cannot carry shell to the server.
if ($Preset -cnotmatch '\A[A-Za-z0-9][A-Za-z0-9._-]*\z') {
  Stop-WithLine '-Preset is a plain name: letters, digits, dots, dashes and underscores, not beginning with a dot or a dash'
}
$KnownPresets = Get-LinuxPresetNames -PresetsJson ([System.IO.File]::ReadAllText((Join-Path $Root 'CMakePresets.json')))
if ($Preset -cnotin $KnownPresets) {
  Stop-WithLine "-Preset is a Linux preset of CMakePresets.json: $($KnownPresets -join ', ')"
}
if ($PSBoundParameters.ContainsKey('Repeat') -and $Repeat -cnotmatch '\A[1-9][0-9]{0,3}\z') {
  Stop-WithLine '-Repeat is how many times each test may run: a whole number from 1 to 9999'
}
$RepeatCount = if ($Repeat) { [int]$Repeat } else { 0 }
if ($Filter -and -not $Test) { Stop-WithLine '-Filter is a -Test option: tools/remote-build.ps1 -Host <alias> -Test -Filter <regex>' }
if ($RepeatCount -gt 0 -and -not $Test) { Stop-WithLine '-Repeat is a -Test option: tools/remote-build.ps1 -Host <alias> -Test -Repeat <n>' }
if ($Filter -and $Filter.Contains([char]0)) { Stop-WithLine '-Filter holds a NUL character, which no process argument can carry' }
# An alias is a name: ssh reads an argument that begins with a dash as an option (-oProxyCommand=...
# runs a command here), and the host is the argument before the remote script. Matched as text, not
# by culture; ssh://host:port is a name here too.
if (-not [regex]::IsMatch($Server, '\A[A-Za-z0-9_][A-Za-z0-9._@:/\[\]-]*\z', [System.Text.RegularExpressions.RegexOptions]::CultureInvariant)) {
  Stop-WithLine '-Host is an ssh alias: letters, digits and . _ @ : / [ ] -, beginning with a letter, a digit or _'
}

foreach ($tool in @('ssh', 'scp', 'tar', 'git')) {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
    throw "$tool not found on PATH. Git for Windows ships all four."
  }
}

# --- -Prune ------------------------------------------------------------------------------------
#
# The facts are gathered here and judged in tools/lib/RemoteTrees.psm1 (Get-RemoteTreeVerdict), a
# pure function tools/linux-build.Tests.ps1 checks over servers written down in the test.

# This repository's checkouts on this machine's disk, in $Root's spelling (the tree id hashes it).
function Get-LocalCheckouts {
  $porcelain = & git -C $Root worktree list --porcelain 2>$null
  if ($LASTEXITCODE -ne 0) { throw "git worktree list failed in $Root; -Stale judges trees by the repository's checkouts" }
  $roots = @()
  foreach ($w in (ConvertFrom-WorktreePorcelain -Lines @($porcelain))) {
    if ($w.Bare) { continue }
    $r = ConvertTo-CheckoutRoot $w.Path
    if (Test-Path -LiteralPath (Join-Path $r '.git')) { $roots += $r }
  }
  return , $roots
}

function Invoke-RemotePrune {
  $listing = @(Invoke-Remote (Get-RemoteTreeListingScript))
  if ($LASTEXITCODE -ne 0) { throw "listing ~/game_engine-remote on $Server failed ($LASTEXITCODE)" }
  $trees = ConvertFrom-RemoteTreeListing -Lines $listing
  $present = { param($p) Test-Path -LiteralPath (Join-Path $p '.git') }
  if ($Stale) {
    $verdicts = Get-RemoteTreeVerdict -Trees $trees -Checkouts (Get-LocalCheckouts) -ThisHost $env:COMPUTERNAME `
                                      -Present $present -KeepUnknown:$KeepUnknown
    Write-Step "checkout trees under ${Server}:~/game_engine-remote$(if ($WhatIfPreference) { ' (-WhatIf: nothing is removed)' })"
  } else {
    # This checkout's own tree, removed whatever the rule would say of it: asking is the reason.
    $verdicts = @($trees | Where-Object { $_.Id -eq $CheckoutId } |
      ForEach-Object { [pscustomobject]@{ Id = $_.Id; Bytes = $_.Bytes; Root = $Root; Stale = $true; Why = 'this checkout''s tree' } })
    Write-Step "this checkout's tree on $Server$(if ($WhatIfPreference) { ' (-WhatIf: nothing is removed)' })"
    if ($verdicts.Count -eq 0) { Write-Host "${RemoteRel} does not exist" }
  }
  $ordered = @($verdicts | Sort-Object @{ Expression = { -not $_.Stale } }, @{ Expression = { $_.Root } }, Id)
  $count = 0
  $bytes = 0.0
  $remove = @()
  foreach ($v in $ordered) {
    $size = if ($null -ne $v.Bytes) { Format-DockerSize $v.Bytes } else { '?' }
    $line = '{0,-7} {1}  {2,9}  {3}  ({4})' -f $(if (-not $v.Stale) { 'keep' } elseif ($WhatIfPreference) { 'stale' } else { 'remove' }),
      $v.Id, $size, $(if ($v.Root) { $v.Root } else { '-' }), $v.Why
    Write-Host $line -ForegroundColor $(if ($v.Stale -and $WhatIfPreference) { 'Yellow' } else { 'Gray' })
    if (-not $v.Stale) { continue }
    $count++
    if ($null -ne $v.Bytes) { $bytes += $v.Bytes }
    $remove += $v.Id
  }
  if ($WhatIfPreference) {
    Write-Host ("-WhatIf: {0} tree(s), {1}, would be removed; nothing was." -f $count, (Format-DockerSize $bytes))
    exit 0
  }
  if ($remove.Count -eq 0) { Write-Host 'nothing to remove'; exit 0 }
  # Each id is twelve hex digits by construction (ConvertFrom-RemoteTreeListing refuses anything
  # else), so the command names nothing outside ~/game_engine-remote.
  $rm = @('cd "$HOME/game_engine-remote" || exit 1', ('rm -rf ' + (($remove | ForEach-Object { "./$_" }) -join ' ')))
  Invoke-Remote ($rm -join "`n")
  if ($LASTEXITCODE -ne 0) { Write-Host "rm on $Server failed ($LASTEXITCODE)" -ForegroundColor Red; exit 1 }
  Write-Host ("reclaimed {0} from {1} tree(s); the compiler cache ~/game_engine-ccache is left alone" -f (Format-DockerSize $bytes), $count)
  exit 0
}

if ($Stale -and -not $Prune) { throw '-Stale is a -Prune option: tools/remote-build.ps1 -Host <alias> -Prune -Stale -WhatIf' }
if ($KeepUnknown -and -not $Stale) { throw '-KeepUnknown is a -Prune -Stale option' }
if ($WhatIfPreference -and -not $Prune) { throw '-WhatIf applies to -Prune only; a build''s is -DryRun' }

if ($DryRun -and $Prune) { throw '-DryRun prints a build''s remote script; -Prune has -WhatIf' }
if (-not $DryRun) {
  Test-Reachable
  if ($Prune) { Invoke-RemotePrune }
  if ($Sync) { Invoke-SyncTree }
}

# A dry run never connects, so it does not know the server's nproc: it prints the shell's own.
$jobCount = if ($DryRun -and $Jobs -le 0) { '$(nproc)' } else { Get-RemoteJobs }
Write-Step "$Preset on $Server (jobs=$jobCount$(if ($Test) { ', with tests' })$(if ($RepeatCount -gt 0) { ", each up to $RepeatCount times" }))"

# FETCHCONTENT_BASE_DIR outside the build tree, so -Clean costs a compile and not a 300 MB
# download, and FETCHCONTENT_UPDATES_DISCONNECTED so a reconfigure never re-fetches a pinned tag.
$lines = @('set -e', "cd `"$RemoteSrc`"")
# The compiler's and the tests' temporary files go beside the tree, on the volume the build is on,
# and not in the system's /tmp: on 2026-10-05 the server's root filesystem was full, a compile died
# with "error writing to /tmp/cc….s: No space left on device", and the build had done nothing wrong.
$lines += "mkdir -p `"$RemoteRoot/tmp`" && export TMPDIR=`"$RemoteRoot/tmp`""
# What names this tree's checkout, for -Prune -Stale: the id is a hash and cannot be read back.
$sq = { param($s) "'" + ($s -replace "'", "'\''") + "'" }
$lines += "printf 'root=%s\nhost=%s\n' $(& $sq $Root) $(& $sq "$env:COMPUTERNAME") > `"$RemoteRoot/checkout.txt`""
if ($Clean) { $lines += "rm -rf `"build/$Preset`"" }
# The compiler cache: the containers' launcher and the same reason for switching precompiled
# headers off (tools/lib/LinuxVolumes.psm1, Get-PresetScript; SDL3 and Jolt use them, and ccache
# will not cache a compile that reads one). ENGINE_CCACHE=0 keeps the launcher on the configure
# line and makes ccache run the compiler directly, so turning the cache off and on never
# reconfigures the tree.
$lines += "export CCACHE_DIR=`"$RemoteCcacheDir`" CCACHE_MAXSIZE=$(Get-CcacheMaxSize) CCACHE_BASEDIR=`"$RemoteCcacheBase`" CCACHE_NOHASHDIR=1"
# The limit is written into the cache's own ccache.conf too, so a `ccache -s` run by hand there reads
# the same 30 GB and an eviction outside this script keeps to it.
$lines += 'mkdir -p "$CCACHE_DIR" && ccache -M "$CCACHE_MAXSIZE" > /dev/null'
if ($NoCcache) { $lines += 'export CCACHE_DISABLE=1' }
$lines += Get-CcacheReportScript
$lines += "cmake --preset $Preset -DFETCHCONTENT_BASE_DIR=`"$RemoteDeps/$Preset`" -DFETCHCONTENT_UPDATES_DISCONNECTED=ON -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON"
$lines += "ccache_snapshot `"$RemoteRoot/tmp/ccache.before`""
$lines += 'build_status=0'
# The shaders first, alone, then everything else (roadmap F31; docs/ci/remote-linux.md, "The
# shaders build first"). Ninja's heavy pool caps how many large slangc compiles run together but
# cannot keep the C++ jobs from running beside one: a pool limits its members and nothing else. On
# 2026-11-29 the server's kernel killed the resolve's largest compile at 17.8 GB resident with a
# 16-job C++ build beside it. With `engine_shaders_all` built on its own, a heavy compile shares the
# machine only with other shader compiles. Those the pool does not bound: it holds only the heavy
# rows, and every shader edge is ready at once, so at the build's own job count the resolve's sixteen
# modules can all run together. So the step's job count is the server's free memory, read there when
# the step starts (MemAvailable), over the most any one compile may measure (the ceiling
# build.shader_pool holds every shader under), at least one and at most the build's jobs: the worst
# case, every job at the ceiling, is the free memory and no more.
$lines += Get-ShaderJobsScript -CeilingMb (Get-ShaderCeilingMb) -MaxJobs $jobCount
$lines += "cmake --build --preset $Preset --target engine_shaders_all -j `"`$shader_jobs`" -- -k 0 || build_status=`$?"
$lines += "cmake --build --preset $Preset -j $jobCount -- -k 0 || build_status=`$?"
$lines += "ccache_snapshot `"$RemoteRoot/tmp/ccache.after`""
$lines += "ccache_report `"$RemoteRoot/tmp/ccache.before`" `"$RemoteRoot/tmp/ccache.after`""
$lines += 'if [ "$build_status" -ne 0 ]; then exit "$build_status"; fi'
if ($Test) {
  # `set -e` off around the tests: a failing suite is a result to collect artefacts for, not a
  # reason to stop before collecting them. Its status is kept and re-raised at the end.
  $lines += 'set +e'
  # The filter as one single-quoted sh word: inside single quotes sh reads every character as itself
  # but the closing quote, and each quote of the filter is written '\'' (close, an escaped quote,
  # open). Until 2026-12-05 (roadmap T303) it went between bare single quotes, so a quote in it
  # ended the quoting and the rest ran as commands on the server. --repeat until-fail:<n> is
  # -Repeat's (CTest 3.17+).
  $testCmd = "ctest --preset $Preset"
  if ($Filter) { $testCmd += ' -R ' + (& $sq $Filter) }
  if ($RepeatCount -gt 0) { $testCmd += " --repeat until-fail:$RepeatCount" }
  $lines += $testCmd
  $lines += 'status=$?'
} else {
  $lines += 'status=0'
}
# The adapter report, always. It is the one artefact that says what this machine's GPU stack can
# do, it costs a process, and on a machine whose driver is being rebuilt the *failure* is the
# reading worth having. `|| true` because "no Vulkan loader" is today's expected answer and is not
# a build result.
$lines += "rm -rf `"$RemoteRoot/artifacts`" && mkdir -p `"$RemoteRoot/artifacts`""
$lines += "`"$RemoteSrc/build/$Preset/bin/engine-cli`" gpu.adapters --report `"$RemoteRoot/artifacts/adapters.json`" > `"$RemoteRoot/artifacts/adapters.txt`" 2>&1 || true"
if ($Fetch) {
  # The artefacts are collected and packed **here**, inside the run's own connection, so that
  # fetching them costs one `scp` rather than one per file. `cp` each with `|| true`: a build that
  # failed before CTest ran has no log, and that is a thing to report rather than to fail on.
  $lines += "for f in `"$RemoteSrc/build/$Preset/Testing/Temporary/LastTest.log`" `"$RemoteSrc/build/$Preset/Testing/Temporary/LastTestsFailed.log`"; do cp -f `"`$f`" `"$RemoteRoot/artifacts/`" 2>/dev/null || true; done"
  $lines += "tar -cf `"$RemoteRoot/artifacts.tar`" -C `"$RemoteRoot`" artifacts"
}
$lines += 'exit $status'

if ($DryRun) {
  Write-Step "dry run: the script one connection would run on $Server (nothing was sent)"
  $lines | ForEach-Object { Write-Host $_ }
  exit 0
}

Invoke-Remote ($lines -join "`n")
$status = $LASTEXITCODE

if ($Fetch) {
  Write-Step "fetching artefacts into $Fetch"
  New-Item -ItemType Directory -Force -Path $Fetch | Out-Null
  # One tarball, packed by the run itself, rather than one `scp` per file — four connections at
  # ten and a half seconds each (see Get-RemoteJobs). `LastTest.log` inside it is every test
  # binary's own stdout and stderr, which is what makes a remote failure diagnosable without a
  # second round trip. A relative path: scp is SFTP and does not expand $HOME.
  $bundle = [System.IO.Path]::GetTempFileName()
  try {
    $scpArgs = $SshOpts + @('-q', "${Server}:$RemoteRel/artifacts.tar", $bundle)
    & scp @scpArgs
    if ($LASTEXITCODE -ne 0) {
      Write-Host '   nothing to fetch: the run did not get far enough to pack any' -ForegroundColor Yellow
    } else {
      $tarArgs = @()
      if ((& tar --version 2>&1 | Select-Object -First 1) -match 'GNU tar') { $tarArgs += '--force-local' }
      $tarArgs += @('-x', '-f', $bundle, '-C', $Fetch, '--strip-components', '1')
      & tar @tarArgs
      if ($LASTEXITCODE -ne 0) { throw "could not unpack the artefacts ($LASTEXITCODE)" }
      Get-ChildItem $Fetch | ForEach-Object { Write-Host "   $($_.Name)" }
    }
  } finally { Remove-Item -Force $bundle -ErrorAction SilentlyContinue }
}

Write-Host ("-- {0} on {1}: {2}" -f $Preset, $Server, $(if ($status -eq 0) { 'ok' } else { "FAILED ($status)" })) `
  -ForegroundColor $(if ($status -eq 0) { 'Green' } else { 'Red' })
exit $status
