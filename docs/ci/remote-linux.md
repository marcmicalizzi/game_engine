# Building on the Linux GPU server, over SSH

`tools/remote-build.ps1` builds and tests this tree on a real Linux machine from the Windows
desktop. It is the third Linux path here and the only one that is a *machine*:

| | Where | What it answers |
|---|---|---|
| [`.github/workflows/ci.yml`](hosted-ci.md) | GitHub's hosted runners | does a fresh checkout build and pass with no GPU, on machines nobody here set up |
| [`tools/linux-build.ps1`](local-linux.md) | a container on this desktop | does it compile under Clang 18 and GCC 13, in minutes |
| **`tools/remote-build.ps1`** | the headless GPU server, over SSH | does it *run* — on a named CPU, a real kernel, that distribution's own compilers, and (since 2026-09-23) a Pascal GPU, the baseline tier |

The container cannot answer the third column. It is Ubuntu 24.04 on the desktop's own Comet Lake
cores, so "it built in the container" says nothing about GCC 14, about clang 22, or about a CPU
with no AVX2 — and every one of those found something the first time it was asked.

## The machine, and the rules for it

Host alias `titanxp` in this desktop's SSH config. Key-only, user `claude`, unprivileged, no sudo,
home on the server's data volume, in the `video` group. Gentoo/OpenRC, kernel 6.16, **Intel Xeon
E5-2670** (Sandy Bridge-EP, 2012: AVX, and none of AVX2, FMA, BMI1/2, F16C, LZCNT or MOVBE), 16
threads, 31 GB, GCC 14.3.1, clang 22.1.8, CMake 4.3.4, Ninja 1.13.2, git 2.55. **No PowerShell, no
X11 or Wayland development files, and none wanted.** Outbound HTTPS works. It is the
`linux-pascal` runner of [self-hosted runners](self-hosted-runners.md).

**Rules, and they are not negotiable.** Work only under `~/game_engine-remote/`. Never attempt
privilege escalation. Install nothing outside that directory. Never touch another user's files.
Leave no background daemon behind. Keep disk use modest and say what it is — this tree's checkout,
build and downloaded dependencies came to **1.4 GB** per preset directory, on a volume with 8.6 TB
free.

**It reboots.** The owner rebuilds the kernel and the NVIDIA 580 driver on it, and while a driver
is out `nvidia-smi` fails, every GPU test skips, and the machine disappears without warning. The
driver has worked since 2026-09-23 — 580.178.04, Vulkan 1.4.312 — and the GPU suites run there now;
[the first run](self-hosted-runners.md#the-first-run-on-the-titan-xp) records what they found.
A reboot or a missing driver is a fact about the machine and never a verdict on the tree:
`remote-build.ps1` retries the connection three times with a backoff and says so in its failure
message. Never try to fix anything on that machine.

## The headless windowing switch

`ENGINE_WINDOW_BACKENDS=auto|none` (`cmake/EngineGraphics.cmake`). `auto` is the default and is
SDL's own detection. `none` builds SDL with no display backend at all, and the `linux-server`
presets set it.

It exists because **both halves of what this tree used to believe about headless SDL were wrong**,
and each cost a build to find out.

### SDL's Unix configure does not fall back; it refuses — and a *partial* X11 is worse

`cmake/EngineGraphics.cmake` used to say that "without X11/Wayland headers on a Linux build
machine SDL simply has no video driver and `window::init()` reports that". SDL 3.4.16 does no such
thing. With neither X11 nor Wayland it ends the configure:

```
CMake Error at .../sdl3-src/cmake/macros.cmake:415 (message):
  SDL could not find X11 or Wayland development libraries on your system. ...
```

and `SDL_UNIX_CONSOLE_BUILD` is the documented way past it (SDL's own
`docs/README-cmake.md`). But a server is not a machine with *no* X11; it is a machine with
*some*, because something pulled `libX11` in years ago. This one has `libX11`, `libXext`, `libXi`,
`libXfixes`, `libXrender` and `libXtst`, and no `Xcursor` and no `Xrandr`. `SDL_X11` therefore
defaults ON, `CheckX11` finds the base library, and the configure dies harder and earlier:

```
CMake Error at .../sdl3-src/cmake/macros.cmake:433 (message):
  Couldn't find dependency package for XCURSOR.  Please install the needed
  packages or configure with -DSDL_X11_XCURSOR=OFF
```

**Detection cannot be trusted to mean "this machine wants windows."** It has to be told, which is
the whole argument for the switch being ours rather than SDL's.

### Turning X11 and Wayland off is not enough to get "no display"

This is the half that would have shipped a lie. SDL's video bootstrap list is tried in order until
one `create()` succeeds (`SDL_video.c`, the loop at `bootstrap[i]->create()`), and **`dummy` and
`offscreen` are in that list and always succeed**. A build with X11 and Wayland off but those two
left on reports a working video subsystem on a machine with no display: `SDL_Init(SDL_INIT_VIDEO)`
returns true, `window::init()` succeeds, and the window and swapchain tests — which skip on "no
display" — would instead *run*, against a driver that cannot make a Vulkan surface. The container
never showed this because it has real X11 headers.

So `none` switches off five things and sets one:

| | Why |
|---|---|
| `SDL_X11=OFF`, `SDL_WAYLAND=OFF` | the two real display backends |
| `SDL_KMSDRM=OFF` | also a display backend, and it wants `libgbm`, which this server does not have |
| `SDL_DUMMYVIDEO=OFF`, `SDL_OFFSCREEN=OFF` | **the pair that would otherwise stand in for a display** |
| `SDL_UNIX_CONSOLE_BUILD=ON` | SDL's own escape from the "could not find X11 or Wayland" check |

`SDL_Init(SDL_INIT_VIDEO)` then fails with `No available video device`, `window::init()` returns
false with that in `error`, and the tests skip printing `no display: SDL_Init(video): No available
video device` — **byte for byte what a full build prints on a machine whose `DISPLAY` is unset**,
which is the property the switch had to have. Events, joysticks and haptics are untouched and
still work: SDL reported `Joystick drivers: hidapi linux virtual` on this server.

### Proving "no X headers", rather than asserting it

`tools/ci/linux.Dockerfile` has two targets. `desktop` is the hosted runner's package set and is
what the four `ci.yml` presets are built in. **`headless` is the same toolchain with none of the
X11, Wayland, Mesa, libdrm or libudev development packages**, and `linux-server` and
`linux-server-debug` are built there — so the claim "this builds where no display development file
exists" is a build that fails if it stops being true, not a sentence. `tools/linux-build.ps1`
picks the target from the preset and never asks:

```powershell
tools/linux-build.ps1 -Preset linux-server -Test        # the headless image, automatically
tools/linux-build.ps1 -Preset linux-server -Shell       # and `ls /usr/include/X11` says no
```

`libudev-dev` is left out of `headless` on purpose. SDL's `CheckLibUDev` is a soft check — no
header means `HAVE_LIBUDEV_H` stays off and SDL polls `/dev/input` instead of subscribing to udev
— and "soft" was worth a build rather than a reading of somebody's CMake. The server *has*
libudev, so the container is the only place the absent case is exercised.

## The presets

| Preset | Compiler | Build type | Baseline | Backends |
|---|---|---|---|---|
| `linux-server` | GCC | RelWithDebInfo | x86-64-v2 | none |
| `linux-server-debug` | Clang | Debug | x86-64-v2 | none |

They are `linux-gcc-release-v2` and `linux-clang-debug-v2` with `ENGINE_WINDOW_BACKENDS=none`, so
they inherit [ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md)'s test baseline rather than restating
it. **v2 is not a preference, it is the CPU**: see the next section for what a v3 build does here.

## The script

```powershell
tools/remote-build.ps1 -Host titanxp                                   # build linux-server
tools/remote-build.ps1 -Host titanxp -Test                             # and run the suite
tools/remote-build.ps1 -Host titanxp -Test -Filter anim                # one module
tools/remote-build.ps1 -Host titanxp -Test -Filter anim -Repeat 20     # each test up to 20 times, to its first failure
tools/remote-build.ps1 -Host titanxp -Preset linux-server-debug -Test
tools/remote-build.ps1 -Host titanxp -Test -Fetch .\out\titanxp        # bring the artefacts back
tools/remote-build.ps1 -Host titanxp -Clean                            # drop the remote build tree
tools/remote-build.ps1 -Host titanxp -Test -DryRun                     # print the remote script; connect to nothing
```

It syncs the working tree, configures, builds with `-k 0`, runs CTest, streams everything to the
caller's console and exits with the remote status. `-Fetch` brings back `LastTest.log` (which is
every test binary's own output), `LastTestsFailed.log`, and a `gpu.adapters --report` taken on the
remote machine.

One remote directory per local checkout, keyed by a hash of the checkout's path — the same rule
`linux-build.ps1` applies to its volumes, and for the same reason: every agent worktree is a
different tree and two of them must not share a build directory.

### How the filter reaches CTest

**The filter reaches the server's `ctest` as one argument of the same characters, and nothing in it
is read as shell** (roadmap T303, 2026-12-05). Everything the server runs is one POSIX sh script,
handed to `ssh` as the remote command, and ssh carries a command *string*, not an argument list:
the server's login shell parses it. Until then the script said `ctest --preset <p> -R '<filter>'`,
so a filter holding a single quote ended the quoting and the rest ran on the server as commands, as
`linux-build.ps1`'s did before T299 ([local Linux builds](local-linux.md#how-the-filter-reaches-ctest)).
T299's answer, the filter as a positional parameter, is not open here: past ssh there is no argument
list to put it in, and a second `sh -c` would need the same quoting one level down.

So the filter is written as **one single-quoted sh word**. Inside single quotes sh takes every
character as itself (a double quote, `$`, a backtick, `;`, `#`, a space, a newline, a backslash)
except the closing quote, and each single quote of the filter is written `'\''`: close the quoting,
an escaped quote, open it again. It is the quoting the script already gave the checkout's path in
`checkout.txt`, and one function writes both. A filter holding NUL is refused, since no process
argument can carry one; an empty filter writes no `-R`. The script pins
`$PSNativeCommandArgumentPassing = 'Standard'` and `$PSNativeCommandUseErrorActionPreference = $false`
for its own scope, as `linux-build.ps1` does, so a red remote status stays an exit code. That the
script then reaches ssh as one argument of the Windows command line, unchanged, rests on reading and
on T299's argument-echo case in `tools.linux_build`, and holds for Windows' own OpenSSH, which reads
its command line by the C runtime's rules as that case's reader does. Git for Windows' ssh, if it
comes first on PATH, parses by the MSYS runtime's rules, which were not read for this, and nothing
here checks them; what it would make of a quote or a backslash inside the script's one argument is
therefore not stated here (on the development machine the one `ssh` on PATH was Windows' own,
2026-12-05). The pin does nothing
before PowerShell 7.3, which has no such variable.

**Refused before anything is reached, synced or printed**, in one line and exit 1:

- a `-Preset` that is not a plain name (letters, digits, dots, dashes and underscores, the pattern
  `linux-build.ps1` holds its names to), or not a visible `linux-` configure preset of
  `CMakePresets.json`, matched case-sensitively: the name is written bare into the configure, build
  and test lines and an `rm -rf`, so a name added to the file later cannot carry shell either;
- a `-Repeat` that is not a whole number from 1 to 9999, and `-Filter` or `-Repeat` without `-Test`;
- a `-Host` that is not a name: an alias is a name of letters, digits and `. _ @ : / [ ] -`,
  beginning with a letter, a digit or `_`, matched as text and not by culture. A leading dash would
  be read by ssh as an option (`-oProxyCommand=` runs a command on this machine).

`-Repeat <n>` is CTest's `--repeat until-fail:<n>`: each selected test runs up to n times and stops
at its first failure, which is how a flaky case is looked for without a second command on the
server.

`-DryRun` prints the script with the filter in it, and `tools.linux_build` holds it there. With
stand-in `ssh` and `scp` that record any start, T299's hostile filter (a single and a double quote,
a semicolon, `$(`, a backtick, spaces, a comment, a newline and a trailing backslash) is read back
by T299's reader of the shell's grammar, which runs nothing, as the test step's one command with the
filter one argument of the same characters; the printed script differs from a plain filter's in the
test step alone. The refusal cases hold, under `-DryRun`, the exit code and the one line; a dry run
starts nothing whether it refuses or not, so they cannot show that nothing is started. That is held
by the order instead: no case runs the script without `-DryRun`, so a case reads its syntax tree and
holds every refusal before the first call, in the script's own body, of `Test-Reachable`,
`Invoke-RemotePrune`, `Invoke-SyncTree` and `Invoke-Remote` (a call inside a function's body is not
one), and each of those calls to be there.

### The shaders build first

On 2026-11-29 the server's kernel killed `slangc` at 17.8 GB resident, compiling the resolve's
largest module at step 278 of 838 with fifteen C++ compiles beside it (roadmap F31). Two things
changed. The module itself then peaked at 2.4 GB on Windows, from 30 ([the resolve's cold
compile](../experiments/resolve-cold-compile.md#where-slangcs-memory-goes-f31-2026-11-29)), and no
shader may measure over the ceiling `build.shader_pool` holds. And the script builds
`engine_shaders_all` — every `engine_shaders()` target — before the rest, so a heavy compile shares
the machine only with other shader compiles: Ninja's heavy pool caps how many heavy compiles run at
once but cannot keep the C++ jobs from running beside one, since a pool limits its own members and
nothing else. The pool's depth is a third of the memory free at the configure, not of the 32 GB
installed.

The pool holds only the heavy rows (eight since 2027-01-01), and when `engine_shaders_all` starts
every shader edge is ready at once, so at the build's own job count the resolve's sixteen modules
could all run together but for the pool: their measured peaks add up to about 21 GB (Windows private
commit; 21,117 MiB), more than the 18.7 GB the server has free beside what else it runs. So the
shader step has a job count of its own, computed on the server when the step starts: `MemAvailable`
from `/proc/meminfo` over the ceiling `build.shader_pool` holds every shader under
(`ENGINE_SHADER_PEAK_CEILING_MB`, 4,096 MiB), at least one and at most the build's jobs. **The worst
case is that many compiles at the ceiling each, which is the free memory and no more**: at 18.7 GB
free, four jobs, 16 GiB at the very worst, and the four largest modules' rows come to 11.5 GB
(11,801 MiB, 2027-01-01). Only the shaders run in that step, so a lower count costs minutes of a
step whose compiles are mostly seconds each.

`-DryRun` prints the script the build's one connection would run and connects to nothing; that is
how the order was checked, the server leg not being run the night it was written, and
`tools.linux_build` holds it (the order, the job count's line and, through a local `sh`, the job
count's arithmetic over figures of its own):

```
shader_jobs=$(shader_jobs "$(awk '/^MemAvailable:/ { print int($2 / 1024) }' /proc/meminfo)" 4096 $(nproc))
cmake --build --preset linux-server --target engine_shaders_all -j "$shader_jobs" -- -k 0 || build_status=$?
cmake --build --preset linux-server -j $(nproc) -- -k 0 || build_status=$?
```

### The sync, and what it costs

**What never goes across:** `.claude/`, the Claude Code harness's per-session settings and the git worktrees its agents build in. They are untracked, the tree does not need them, and a live agent worktree changes while tar reads it, which made the sync fail with "file changed as we read it" on 2026-09-23 and the gate report nothing built. The script drops them from the list after `git ls-files`, and `.gitignore` now ignores the directory as well.

Git for Windows ships `ssh`, `scp` and `tar`. It does **not** ship `rsync`, and rsync needs a
binary at both ends. So:

1. `git ls-files -z --cached --others --exclude-standard` — tracked files plus untracked ones git
   is not ignoring, which is what makes *uncommitted* work testable and is the reason this script
   exists rather than "push a branch and build it there".
2. `tar` packs exactly that list; `scp` copies the tarball and a newline-separated manifest of the
   same list; the remote `tar` unpacks it.
3. The remote then deletes every file under the tree that is not in the manifest, `build/`
   excepted. Tar cannot do this half, and without it a file renamed on Windows leaves its old copy
   behind, still compiling, for as long as the remote directory lives.

**The tarball is unpacked beside the tree, and only files whose bytes changed are copied into
it**, with a fresh mtime; an unchanged file keeps its old one. Unpacking straight into the tree,
which is what the script did until 2026-09-23, restores every file's *Windows* mtime — and a
source edited locally while a remote build was still compiling its previous text is then older
than the object built from the old one, so ninja never rebuilds it. It happened the first time
anyone overlapped the two: a warm-up build started before an edit compiled the old
`settings.cpp` a few minutes after the edit, and the next run recompiled only the test file and
failed to link it against the stale library ("undefined reference to
`renderer::unavailable_reason`"). The new rule is rsync's checksum comparison done with `cmp`,
so a run costs no rebuild it did not cost before. A tree already left stale by the old rule is
fixed once with `touch` of the edited files under `~/game_engine-remote/<checkout-id>/src`, or
with `-Clean`.

**Measured**, LAN, 632 files, 7.4 MB packed: **22.4 s**, repeatably, and **21 s of that is two SSH
connections**. See "Connections, not bytes" below — the transfer itself is about a second, and
sending the whole tree every time rather than a delta is not what this costs. `content/samples/`
and `ddc/` are git-ignored and never travel — and because step 3 deletes whatever the manifest
does not name, samples copied into the remote tree by hand, and the remote's `ddc/`, are **gone
after the next run**: copy the samples after the build you mean to use, not before it, and expect
the first run of a scene to rebuild its derived data (found 2026-09-24, when a flythrough started
after a gate run could not find its Khronos samples).

### Connections, not bytes

`ssh titanxp true` takes **10.6 s**, every time, from Windows' own OpenSSH client and from Git for
Windows' msys one alike — so it is the far side, and on a machine we may not touch it stays.
Profiled against the pieces, nothing else is close:

| | |
|---|---|
| `git ls-files -z` | 0.16 s |
| `git ls-files -s` (the modes) | 0.13 s |
| `tar` create, 7.4 MB | 0.24 s |
| **one SSH connection, no work** | **10.56 s** |
| `scp` of the tarball | 11.10 s (10.6 of it the connection) |
| remote `tar -x`, 632 files | 10.59 s (ditto) |

`ControlMaster` is the usual answer and is **not available here**: Windows OpenSSH does not
implement multiplexing, and Git for Windows' msys ssh answers a `ControlPath` with
`mux_client_request_session: read from master failed`. So the script spends connections instead:
reachability reads `nproc` on the way past, the tarball and both manifests go in one `scp`,
unpacking and configuring and building and testing and the adapter report are one `ssh`, and
`-Fetch` brings back a single tarball the run packed rather than four files. **Four connections a
run, five with `-Fetch`, against a naive eight** — a minute of wall clock. A warm no-op run is
**61.7 s**, of which 42 s is the tax.

Two more the sync had to learn:

- **The executable bit does not survive.** NTFS has no mode bits, so a `tar` built from the
  Windows working tree records 0644 for everything, `tools/docs-gate.sh` arrives
  non-executable, and `tools.docs_gate` — the one bash test a machine with no pwsh still
  registers — fails eighteen times with `Permission denied` and exit 126. The container never
  showed it, because Docker's bind mount of a Windows path reports everything as 0777. The modes
  come from `git ls-files -s`, whose first column is 100755; five files in this tree. An
  *untracked* file has no index entry and arrives 0644.
- **`find` must `-prune`, not filter.** `-not -path './build/*'` keeps build/ out of the output
  but still walks a gigabyte of object files; the first version of the stale-file sweep spent 11 s
  a sync statting things it then discarded.

Three Windows details that each cost a run to find, recorded so the next person does not:

- **`tar` is ambiguous on Windows.** Windows 11 ships bsdtar as `C:\Windows\System32\tar.exe` and
  it comes first on PATH in PowerShell; Git for Windows ships GNU tar, which is what Git Bash
  finds. GNU tar reads `C:\Users\...` as *the host `C`* and needs `--force-local`; bsdtar does not
  accept that flag at all. The script asks `tar --version` which one it has.
- **`scp` does not expand `$HOME`.** Since OpenSSH moved scp onto the SFTP protocol,
  `host:$HOME/x` is a literal path with a dollar sign in it. SFTP starts in the home directory, so
  scp gets a relative path and only the `ssh` command lines carry `$HOME`.
- **PowerShell has no input redirection.** `<` is a reserved operator, so a tarball goes over as a
  file rather than down a pipe; and a PowerShell double-quoted here-string expands `$f` and
  `$(...)` before `sh` ever sees them, so the remote script is a single-quoted here-string with
  its three values substituted afterwards.

### A server that answers and then says nothing

On 2026-11-17 three rows' runs sat at `== reaching titanxp` for hours. The reach step was
`ssh -o BatchMode=yes -o ConnectTimeout=20`, three attempts, and no bound of its own, and
**`ConnectTimeout` covers less than its name says**. Measured on 2026-11-18 with Windows' OpenSSH
9.5 against a listener on 127.0.0.1:

| the server | `ConnectTimeout=5` alone | with `ServerAliveInterval=2`, `ServerAliveCountMax=2` |
|---|---|---|
| accepts, sends nothing | gives up at 5.6 s, "timed out during banner exchange" | the same |
| accepts, sends its banner, then nothing | **still waiting at 30 s**, and for as long as anyone waits | gives up at 4.4 s, exit 255 |

The second row is a machine half up: sshd answering while what is behind it is not. So every
connection the script makes — the reach step, the `scp`, the build's one long `ssh` — now carries
`ServerAliveInterval=15` and `ServerAliveCountMax=4` (`tools/lib/RemoteSsh.psm1`), and a server
silent for a minute is given up whatever the connection was doing. The keepalive costs nothing on a
build: the server answers it from its own loop however busy the compiler keeps the machine.

The reach step is bounded as a process besides, because a server that answers its keepalives and
never finishes the command is bounded by nothing ssh has: past `-ReachSeconds` (60; a connection
here costs 10.6 s and `uname; nproc; uptime` none) the ssh is stopped and the attempt counted as one
that found nobody. After `-ReachAttempts` (3) the script writes one line and exits **69**
(EX_UNAVAILABLE), never a PowerShell error record, so a caller waiting on it reads a fact about the
machine. `tools.linux_build` holds both to a listener of its own on loopback that sends a banner
and nothing else: the keepalive with a two-second interval, and the whole script with
`-ReachSeconds 3 -ReachAttempts 1` (about 6 s, against a run that was still at "reaching" when the
case's 75 s ran out before the mend). No real host is contacted.

### What the suite is missing there, and why

`cmake/EngineTesting.cmake` does not *fail* a pwsh test on a machine without pwsh, it does not
**register** it. This machine has no PowerShell and is not getting one, so six tests do not exist
in a remote run:

| Not registered | What it checks |
|---|---|
| `lint.banned_patterns` | the container rule, the flecs confinement, the temp-path rule |
| `tools.lint` | that lint's own rules still match |
| `tools.new_capability` | ADR-0027's scaffold |
| `docs_check` | every module has a page, every ADR is indexed, every link resolves |
| `tools.docs_check` | that check's own rules |
| `tools.machine_lock` | the lock protocol the GPU lock and the container build lock share |

All six touch only files and are machine-independent, so the container and the hosted runner
cover them completely; nothing is *only* checked here. `tools.docs_gate` **is** registered — it is
bash, and the machine has bash and git. Everything else in the suite runs: the remote CTest total
matches the container's `linux-gcc-release-v2` count minus exactly those six.

### FetchContent, cold, from this machine

Every pinned URL is reachable from this machine: doctest, meshoptimizer, Vulkan-Headers, volk,
VMA, SDL3, Tracy, flecs, Jolt, SQLite and Recast all clone over HTTPS with no proxy
configuration, first try. The first seven alone are **299 MB** and took 1 m 46 s to fetch; a
configure that still had four to clone finished in 1 m 37 s, so **a genuinely cold configure is
two to three minutes** and effectively all of it is `git clone`. A reconfigure with everything
present is **6 s**, because `FETCHCONTENT_UPDATES_DISCONNECTED=ON` stops the git-based
dependencies re-fetching a tag that is pinned anyway. The sources live in
`~/game_engine-remote/<id>/deps/<preset>/`, outside the build tree, so `-Clean` costs a compile
and not a download.

## What a v3 build does on this CPU, and the hole it found

`platform::require_cpu_baseline()` (ADR-0031 decision 5) had only ever been unit-tested. On real
Sandy Bridge it does exactly what it promises. `engine-cli` from a `linux-gcc-release` build:

```
engine: this build needs x86-64-v3 and this CPU has no AVX2, FMA, BMI1, BMI2, F16C, LZCNT,
MOVBE (Intel(R) Xeon(R) CPU E5-2670 0 @ 2.60GHz); rebuild with -DENGINE_CPU_BASELINE=v2
(preset msvc-release-v2 or linux-gcc-release-v2), see docs/adr/0031-minimum-cpu-x86-64-v3.md
```

exit **78**, on stdout and stderr both, one line, naming the build's baseline, the missing
features, the CPU and the way out. That is the decision working.

**The hole was next to it** (2026-09-20). A v3 build never got as far as running `engine-cli`,
because the *build* runs a binary of its own:

```
[126/976] schemac: schemas
FAILED: [code=260] schemas/generated/schemas/include/schemas/provenance.h ...
```

260 is ninja's 256 + SIGILL. `tools/schemac` is a standalone, standard-library-only tool that
links no engine module — by design, so that it builds before `core/` exists — and therefore has no
`platform::require_cpu_baseline()` to call. Run by hand it is `Illegal instruction (core dumped)`,
exit 132, with nothing printed. Six minutes of compiling for a build that could never have worked.

For two days `cmake/EngineCpuBaseline.cmake` refused such a configure instead (a native v3 build
whose `/proc/cpuinfo` lacked `avx2` stopped with a message, `ENGINE_ALLOW_UNRUNNABLE_BASELINE` the
way past it). That stopped the six wasted minutes and was the wrong rule, because it forbade
building a v3 product on this machine at all when the only thing that could not work was a tool
that never ships. **[ADR-0034](../adr/0034-host-tools-build-for-the-build-machine.md) replaced
it:** a *host tool* — anything the build runs on the build machine — is declared with
`engine_host_tool()` and compiled for the compiler's default, not for `ENGINE_CPU_BASELINE`, and
`build.cpu_baseline` checks after every build that host tools carry no instruction-set flag,
everything else carries all of it, and nothing the build runs is anything but a host tool.

**It also refused every v3 configure on every *other* Linux machine**, AVX2 or not, and this
server was the one place that could not show it: the kernel writes `flags\t\t: fpu ...` with
*tabs* between the key and the colon, the pattern allowed only spaces, and so it never matched —
which on Sandy Bridge is the right answer for the wrong reason. The container's first v3 configure
after the check landed (2026-09-22, on an i9-10980XE with AVX2 and AVX-512) stopped with its
message, and the pattern was fixed to take `[ \t]*` the same day, hours before ADR-0034 removed the
check altogether. A check that is only ever exercised where it should fire has not been tested.

**Cross-checked here, 2026-09-22.** `linux-server` configured with `-DENGINE_CPU_BASELINE=v3` into a
build directory of its own (`build/v3-crosscheck`, beside this checkout's others): the configure
succeeds, **all 976 targets build with none failing** in 10 min 7 s (at a load average of 15 from
other work), and `[117/976] schemac: schemas` — the step that used to be code 260 — passes;
`schemac` itself runs and exits 2, its usage error. `engine-cli` prints the line above and exits
78. CTest fails 49 of 52, every one an engine test executable exiting 78 with the same line, the
first being `schemac` (#4 — `engine_schemac_tests`, a *test* of the tool, which carries the
baseline as a test should); the three that pass read files and run no engine code, and one of them
is `build.cpu_baseline` saying *829 of 841 translation units carry `-march=x86-64-v3`, the other
twelve are schemac's seven and `core/platform`'s five, and the build runs [engine_schemac]*. So a v3
build on this CPU now fails exactly where ADR-0031 designed it to: at the first engine binary that
runs, which is after the build — CTest's first test, or this script's adapter report — with a
sentence.

The script to repeat it, run over SSH from this checkout's remote directory:

```sh
cd ~/game_engine-remote/<checkout-id>/src
cmake --preset linux-server -B build/v3-crosscheck -DENGINE_CPU_BASELINE=v3 \
  -DFETCHCONTENT_BASE_DIR="$HOME/game_engine-remote/<checkout-id>/deps/linux-server"
cmake --build build/v3-crosscheck -j 16 -- -k 0      # builds to the end
build/v3-crosscheck/bin/engine-cli engine.methods    # one line, exit 78
```
## Measured times

Xeon E5-2670, 16 threads, `-Jobs 16`. The machine's load is noted because it is shared with the
owner's work; these are wall-clock upper bounds, not costs
([bench](../subsystems/bench.md#measuring-on-a-shared-machine)).

| | `linux-server` (GCC 14.3) | Load average at the start |
|---|---|---|
| Sync, 632 files / 7.4 MB packed | 22.4 s (21 s of it two SSH connections) | — |
| Configure with **four of eleven dependencies still to clone** | 1 m 37 s | 0.9 |
| Configure with every dependency already in `deps/` | 1 m 02 s | 1.5 |
| Cold build, 972 targets, `-j 16` | **9 m 03 s** (114 m of CPU) | 1.7 |
| Warm reconfigure | 6.1 s | — |
| Warm no-op build | 0.15 s | — |
| Full CTest suite, 49 tests | **3 m 30 s** | 9.9 |
| Full CTest suite, 53 tests, **with the GPU tests running** (2026-09-23) | **5 m 48 s** (`renderer` 78 s, `gfx` 39 s, `engine_cli` 31 s) | 0.6 |
| Sync that compares contents before copying (669 files, 8.8 MB) | 25.6 s, against 23.9 s for the plain unpack | 0.6 |
| A warm end-to-end run, nothing to do | 61.7 s | — |

`linux-server-debug` (clang 22.1.8, Debug) tests in **6 m 03 s** — asserts and iterator checking,
on 2012 cores — and in **10 m 23 s** with the GPU tests running (2026-09-23, load 0.7 at the
start: `renderer` 165 s, `gfx` 48 s, `engine_cli` 29 s), 53 of 53. The difference is the GPU suites
running at all, the renderer's most of all: until that day the driver was out, and on its first
day back the renderer could not be created there
([self-hosted runners](self-hosted-runners.md#the-first-run-on-the-titan-xp)).

By 2026-10-20 the `renderer` suite alone takes about 37 minutes there (2,195 s on gate b30 and
2,207 s on b32: the water, flora, fire and HUD tests that landed in October), which is why the
`linux-server` presets set `ENGINE_TEST_WORK_TIMEOUT_S` to 3,600 (`CMakePresets.json`): the
default 600 s of work plus the 1,800 s lock wait was being spent on work alone, and batch 33's
heavier flora scenes (G73, R65) ran it past 2,400 s and into a timeout on 2026-10-21. A test's
ceiling there was then 5,400 s. By 2026-11-04 the suite took 4,361 s there (gate b51), and on
2026-11-05 batch 52's new renderer tests (the cascade cut at three sun elevations, the chain's
capacity cases, the stochastic material case) ran it past 5,400 and into a timeout (gate b52), so the
presets now set 7,200: a ceiling of 9,000 s. **On 2026-11-09 (gate b57) it ran past that too** —
6,389 s on gate b56, and on b57's first run it was still in its last files when the 9,000 s ran
out, on a stack that carried R69 stage 3 (pulled before the second run) and on a server that ran
every long test about three-tenths slower than it did six hours later (`water` 1,656 s against
1,268, `engine_view` 1,934 against 1,436; its load was not recorded, so the cause is not known) — and the suite was then registered as four CTest tests (ten since T476), `renderer.1` to `renderer.4`,
the test files dealt round them in name order (`engine_module_tests(... PARTS 4)`, doctest's
`--source-file=` filter; [renderer](../subsystems/renderer.md#testing)), each under the same
ceiling; the budget stays at 7,200. The second run, as parts and without stage 3, took 862, 1,414,
3,306 and 1,107 s (6,689 s together, a twentieth over b56; 1,164 s on the RTX 5090 in `msvc-debug`
against 996), so the batch's own new cases (G136's hand-off, G137's sward) were not what ran it out:
a slow day on a suite at seven-tenths of its ceiling was. The deal is by name and blind to cost,
which is why the third part holds half of the suite there; since T77 it is by `cmake/test-costs.txt`'s
seconds where the table has them, and the table's rows are to come from this server's log, the
slowest card being the binding one ([parts dealt by cost](what-to-run.md#parts-dealt-by-cost)). The
server's preset runs four tests at once since T77 (`execution.jobs`), its GPU tests still one at a
time ([jobs](what-to-run.md#jobs)) — two at a time on gate b67 alone, when T89's second chain
reached the server and four long tests gave up at their deadline; since T171 a preset whose work
allowance does not fit twice into the lock wait gets one chain
([one chain where a test outruns its deadline](what-to-run.md#one-chain-where-a-test-outruns-its-deadline)). Since the same day the server leg **runs beside the merge and does not hold it** (the owner, 2026-11-09; [what to run](what-to-run.md)): the merge goes ahead on the Windows half and the containers, the server's verdict follows, and a red one opens a fix row at the top of the next batch. The suite grows with every batch and the card does not;
splitting it into parts CTest runs side by side is the next answer, not a third raise.

**Disk: 2.1 GB for one preset, 3.6 GB for both** — checkout and build trees 1.5 GB, downloaded
dependencies 2.2 GB — under `~/game_engine-remote/<checkout-id>/`, on a volume with 8.6 TB free.
`-Clean` drops the build tree and keeps the dependencies. Nothing is written anywhere else on that
machine and no daemon is left running.

## The compiler cache

The server has ccache (4.13.5, Gentoo's), and every `remote-build.ps1` compile goes through it, the
engine's and every FetchContent dependency's: the configure carries the containers' launcher
(`-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`) and their
`-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON`, for their reason — SDL3 and Jolt use precompiled headers,
and ccache will not cache a compile that reads one ([local Linux](local-linux.md#the-compiler-cache)).
The build prints the containers' two lines after it: how many compiles came from the cache, and the
cache's size against its limit.

- **The cache is `~/game_engine-ccache`, 30 GB**, shared by every checkout's tree on the machine. It
  is its own directory rather than ccache's default (`~/.cache/ccache`, 5 GB) so that its limit is
  the containers' and nothing else the account compiles evicts it; the script writes the limit into
  that directory's `ccache.conf` too, so a `ccache -d ~/game_engine-ccache -s` by hand agrees.
- **`base_dir` is `~/game_engine-remote`**, the parent of every checkout's directory. The containers
  need none, because every checkout is `/src` inside one; here each is
  `~/game_engine-remote/<checkout-id>/`, and its compiles name sources, includes and dependencies by
  absolute paths under it. Rewritten relative to the build directory, they are the same text in every
  checkout. **`hash_dir` is off** because `linux-server` is RelWithDebInfo: with `-g`, ccache hashes
  the build directory GCC records as the compilation directory, and every checkout would miss. The
  price is the Windows half's — a cached object's debug information names the checkout that
  compiled it first — and nobody debugs on that machine.
- **`ENGINE_CCACHE=0`** compiles everything for that run: the launcher stays on the configure line
  and `CCACHE_DISABLE` makes ccache run the compiler directly, so switching it never reconfigures.

What it misses on purpose: a source that *uses* a checkout's absolute path from a `-D` value —
`ENGINE_SOURCE_DIR`, `ENGINE_APP_PATH` and the rest that test targets get — because `base_dir`
rewrites path arguments and not the insides of a definition. In the warm run 201 of the 1576
compiles carried one; a source that does not expand the macro misses ccache's direct mode and hits
its preprocessed one (the output is the same text), and one that does is compiled once per
checkout: most, by that count, of the warm run's 97. Since T395 only a source that reads such a
macro is compiled with it ([the paths a test is compiled with](test-paths.md)), so the others should
hit the direct mode here too; not measured again.

Measured 2026-10-20, `-Preset linux-server -Test -Filter "tools|docs|lint"` (the filter selects one
test there, since the PowerShell ones do not exist on that machine), each from a checkout the server
had never seen, so each run also cloned the dependencies and configured from nothing:

| | Cold: empty cache | Warm: a second checkout, the cache from the first |
|---|---|---|
| Configure, dependencies cloned | 2 m 46 s | 2 m 52 s |
| Compiles from the cache | 0 of 1521 | **1424 of 1521** (93.6%: 1302 direct, 122 preprocessed) |
| End to end, sync to exit | 52 m 41 s | **11 m 00 s** |
| Cache size after | 0.5 GB of 30 | 0.5 GB of 30 |
| Machine state | load 0.6 at the start; **the gate's own `linux-server` run** (a full build, then the whole suite) started on the server ten minutes in, and the two builds shared the 16 threads for most of the run (load 18 at its end) | the gate's run's CTest suite, GPU tests included, throughout (load 15) |

Both are upper bounds, the cold one by far: 1521 compiles at 16 jobs took nine minutes for 972
targets on a quiet machine (above), and this one shared the CPU with a second build of the same
tree. The warm run's 11 minutes
are mostly what the cache does not touch: the sync, the dependencies' clone and configure, and the
links.

## Trees that outlive their checkout

Every checkout that ever ran `tools/remote-build.ps1` left a tree on the server,
`~/game_engine-remote/<checkout-id>/` — its source, its build directories and its downloaded
dependencies — and nothing removed one, so they accumulate at a worktree's rate, as the containers'
volumes did before `linux-build.ps1 -Prune`. Two switches, on that script's pattern:

```powershell
tools/remote-build.ps1 -Host titanxp -Prune                 # this checkout's tree, then exit
tools/remote-build.ps1 -Host titanxp -Prune -Stale -WhatIf  # every stale tree, listed; nothing removed
tools/remote-build.ps1 -Host titanxp -Prune -Stale          # ... and removed
```

`-Stale` prints one line per tree — `keep`, `stale` (under `-WhatIf`) or `remove`, the id, its
size from `du -sb`, the checkout that names it, and why — and the total. The rule
(`tools/lib/RemoteTrees.psm1`, tested in `tools.linux_build`):

- **A tree touched in the last hour is kept**, whatever else is true: a build may be writing it,
  and the sweep never races one. Its age is the newest of the tree, `src/` and `tmp/`, which every
  run rewrites before it compiles.
- **The id cannot name its checkout**: it is twelve hex digits of SHA-256 over the checkout's path,
  the containers' volume id. So since batch 33 every run writes `<id>/checkout.txt` with `root=` (the
  path) and `host=` (the machine's name). A marker naming another machine is kept, because whether
  its checkout exists is that machine's to say; one naming this machine is stale when that checkout
  is gone from disk.
- **A tree with no marker** (every tree before batch 33) is kept when its id is the id of a checkout
  of this repository on this machine's disk (`git worktree list`, each checked for a `.git`), and
  otherwise stale: nothing names it. `-KeepUnknown` keeps those instead, for a server another clone
  or machine has built on.
- Only directories under `~/game_engine-remote/` named by twelve lower-case hex digits are trees;
  the compiler cache (`~/game_engine-ccache`) and the rest of the home directory are never looked
  at, and a removal names each tree as `./<id>` from inside that directory.

**The first sweep, 2026-10-20, `-WhatIf` only** — nothing was removed; the owner decides. 91
trees: 88 stale, every one for having no marker and no checkout on disk, **371.83 GB** between them
(2.25 to 6.98 GB each, among them the cache follow-ups' `3811bb688fd9`); three kept — the primary
checkout's (3.88 GB) and `cf43458762cb` (6.98 GB), whose worktree is still on disk, matched by id,
and the gate's (7.15 GB), touched within the hour. The listing took about ten minutes, nearly all of
it `du` walking 380 GB on the server; it reads, and writes nothing.

## What GCC 14 and clang 22 found

The tree had never been compiled by either. Between them they found **one** thing, and it was in
neither the engine nor its warnings.

**GCC 14.3.1: nothing.** 972 targets with `-Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast
-Wcast-align -Wdouble-promotion -Wformat=2` and `-Werror`, and the only two warnings in the whole
log are in Tracy's own sources (`TracyProfiler.cpp` ignoring `pipe()`, `TracySysPower.cpp`
ignoring `fscanf()`, both `-Wunused-result`), which is third-party code compiled as such. Nothing
in `core/`, `foundation/`, `domain/`, `systems/`, `apps/` or `tools/` produced a diagnostic. That
is a better result than GCC 13 in the container had any right to predict and is worth recording as
a negative: **a GCC major version was not, this time, a source of new warnings.**

**clang 22.1.8: one, 1,797 times, and it is doctest's.** `-Wc2y-extensions` is new in clang 22 and
fires on `__COUNTER__`, which C standardized only in C2y; `DOCTEST_ANONYMOUS(x)` is
`DOCTEST_CAT(x, __COUNTER__)`, so every `TEST_CASE` in the tree tripped it and `-Werror` ended the
build. Every occurrence was in a `tests/` file and **none in engine code**. Marking doctest
`SYSTEM` does not help: clang suppresses diagnostics *inside* a system header and reports this one
at the expansion site, which is our `.cpp`. The fix is in `cmake/EngineTesting.cmake` and is as
narrow as it can be — one diagnostic, on Clang 22 and newer only, on `engine_test_main`'s
INTERFACE, so it reaches test executables and nothing else in the tree. An engine translation unit
that ever uses `__COUNTER__` will still be warned about.

**CMake 4.3.4 configures this tree**, which the container (pinned at 3.28, the floor the presets
promise) cannot tell you. Worth knowing before a rolling distribution is treated as a risk.

### And one thing that is not a compiler's fault

On this CPU the engine found its own edge, described above: a v3 build cannot run here, the
startup check says so correctly for every app, and `tools/schemac` — which the build itself runs
— had no check to say it with. It was a configure-time refusal for two days; [ADR-0034](../adr/0034-host-tools-build-for-the-build-machine.md) made it a host tool, and a v3 build here now builds to the end.

## When it goes wrong

- **`remote-build: <host> is not reachable over SSH after 3 attempt(s) (...)`, exit 69** — the
  machine is rebooting, or half up (see "A server that answers and then says nothing" above). It
  is not a build failure. Try `ssh titanxp uptime` by hand.
- **`Couldn't find dependency package for XCURSOR`** — an `auto` preset on a machine with a
  partial X11. Use `linux-server`.
- **`[code=260]` (SIGILL) from a build step** — should not happen any more: `schemac` is a host
  tool ([ADR-0034](../adr/0034-host-tools-build-for-the-build-machine.md)). If it does, the step runs
  an executable of this build that was not declared with `engine_host_tool()`, and
  `build.cpu_baseline` on any machine that can finish the build names it.
- **An undefined reference to a function that plainly exists, or a test that behaves like the
  code before your edit** — a stale object from before the sync compared contents (see "The sync,
  and what it costs"). `touch` the edited files on the remote once, or `-Clean`.
- **A test that fails only here** — check `LastTest.log` from `-Fetch` first. The six pwsh tests
  above are *absent*, not failing; a run that reports fewer tests than the container is expected.

**"No space left on device" from the compiler, with the build volume nearly empty.** The server's root filesystem is separate from the volume the tree is on, and it fills with other people's work. Until 2026-10-05 the compiler's temporary files and the tests' scratch directories went to the system's `/tmp`, on root, and a merge gate died there with `error writing to /tmp/cc….s`. The script now exports `TMPDIR` as a `tmp` directory beside the remote tree, so a build and its tests write only to the volume they are on. A full root disk is still worth telling the machine's owner about: `ssh <host> df -h /` says so in one line.
