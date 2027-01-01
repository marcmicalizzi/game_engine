# The hosted jobs, and how to read a red one

`.github/workflows/ci.yml` builds and tests a fresh checkout on GitHub's machines on every push to
`main` and every pull request. It decides no merge: the gate does, on the project's own machines
([what to run](what-to-run.md), [the gate](gate.md)). What it adds is a machine nobody here set up,
with no GPU, no compiler cache, no warm build tree and a compiler GitHub chooses, which is what a
contributor has.

## What each job proves

| Job | What its pass means | What it does not mean |
|---|---|---|
| Documentation gate | an interface change came with its page; links and licences hold | nothing was built |
| `linux-clang-debug`, `linux-gcc-release` | the tree compiles with warnings as errors on Clang 18 and GCC 13, and every CPU test passes | nothing was drawn: every GPU test skips |
| `linux-clang-minimal`, `linux-clang-no-ecs` | no part of the tree leans on a capability that is off | as above |
| `linux-clang-asan` | no CPU test reaches undefined behaviour, a bad access or a leak | nothing about shaders or device code |
| `msvc-debug`, `msvc-release`, `msvc-asan` | the same for MSVC, at the version on GitHub's image | not the version the binaries ship from |

## Reading a red job without signing in

A job's log needs a sign-in; its annotations are public, on the run's page and through the REST API
(`/repos/<owner>/<repo>/check-runs/<job id>/annotations`). Until roadmap T385 (2026-12-21) a red
job's only annotation was "Process completed with exit code 1", so the Windows jobs were red for a
month with nobody able to say why from outside. Now a job whose Build or Test step failed ends in
the step "What failed", which runs `tools/ci/annotate-failure.ps1` over the output that step left
and says:

- every failed build step or test by name in one annotation, a timeout told from a failure and a
  crash given its exit code, with the runner's free disk and memory at that moment; where the names
  do not fit in one message, how many more there are;
- for the first eight, the telling lines themselves: a compiler's, a linker's or slangc's error, the
  warning that `/WX` made one, a sanitizer's headline, a failed check with its case and its values,
  an engine assertion, a fault's line and the case it names (the last two such lines a test printed,
  beside its other lines and not instead of them, since a test may quote the faults of children that
  die on purpose); and where there is none, the last words of the step or the test.

Eight names and 4,000 characters, because the runner keeps ten errors a step and cuts a message at
4,096 (`actions/runner`, `ExecutionContext.cs`, read 2026-12-21). A step before the configure, "The
runner", says what the machine is (image, compiler, SDK, processors, disk, memory), pass or fail, so
a break that arrives with a new image shows as one: `windows-latest` moves without a commit here.

It cannot turn a job green or red. The build and the suite are piped into a file as well as the log,
and each step still ends with the program's own exit code (`exit $LASTEXITCODE` in PowerShell,
`pipefail` in bash); the reading step runs only after a failure, and the script always exits 0, a
fault of its own included. It quotes only what the log holds and three variables of the image by
name, so it shows no secret a log would not. What it does not name: a failure of the checkout, the
toolchain's installation or the configure, whose step's name on the run's page is all there is.

## A cancelled run is not a red one

A push replaces the run in progress on the same branch, on `main` as on a pull request: of the 40
runs of `main` before 2026-12-21, 23 were cancelled by the next push, and the sanitizer job takes
two to three hours. A cancelled job runs no "What failed" step and names nothing; read the newest run
in which the job reached its end. Each push still gets its own documentation gate, which answers in
seconds and compares that push alone, so a queue that made `main`'s runs wait for each other would
have to leave that job out of it.

## What the Windows build said, and what answered it

Read from the annotations of the run on `main` at `4e6965f0f` (image `win25-vs2026`, cl
14.52.37032.0, newer than the compiler the gate builds with, which reports none of these). Each
line is one cause and one commit. **No line here was compiled by MSVC**: the sandbox the mends were
written in has no Windows toolchain, so each is a reading of the source, proved only not to change
what GCC 13 and Clang 18 build, and the next hosted run accepts or rejects it.

- **2026-12-22, C4834, a discarded result** (all three presets), at
  `domain/geometry/src/surface_binding.cpp`, `std::frexp(m, &e);` called for its exponent alone:
  that compiler's library marks the function `[[nodiscard]]`. The exponent is now asked of
  `std::ilogb`, plus one, behind the same guard (positive and finite), where the two agree for
  every float: compared here over all 2,139,095,039 positive finite f32, subnormals included, and
  10,234 f64 across every exponent, on glibc under both compilers, with none different. Three more
  statements of the same shape that the annotations did not name are mended with it
  (`domain/gfx/tests/ground_detail_reference.h` and `_v2.h`, `apps/engine_content/normal_cases.cpp`,
  each a `frexp` then `ldexp(1.0, e - 1)`, now `ldexp(1.0, ilogb(m))`); the two test references
  differ from before for an infinite argument only, where `frexp`'s exponent was unspecified.
  Unverified on MSVC.
  **2026-12-30, superseded:** main mended the same four statements another way, keeping `frexp`
  and casting its result to `void`, and where the two met main's form stands; no `ilogb` form is
  in the tree, and the comparison above is kept as a record of what was tried.
- **2026-12-22, C4756, overflow in constant arithmetic** (`msvc-release` only), named at
  `domain/flora/src/kit.cpp` (`build_skirt`'s first line), `domain/flora/src/palm.cpp`
  (`build_trunk`'s first line) and `domain/deadwood/src/deadwood.cpp` (inside `solve`). The
  optimizer names where a folded expression landed, so the expression is **a reading, not a
  finding**: each of the three functions keeps a lowest height in f64 from the stand-in `1e300`,
  over heights that are f32 widened, and hands it to `flora::add_to_seat`, which narrows it to f32;
  on the path where no height compares, the narrowing is of the constant `1e300`, outside f32's
  range, and it is the only f64 constant outside that range any of the three converts. The mend
  keeps the value handed to the seat as the f32 the positions hold, from an infinity, which is
  what narrowing `1e300` gave: the seat's three numbers are the same for every input (a NaN and an
  infinite height included, by the same comparison), and the skirt's depth still reads the f64
  with its stand-in, so no built byte moves. Unverified on MSVC.
- **2026-12-22, C4756 again** (`msvc-release` only), named at `domain/flora/src/root_stem.cpp`
  inside `fit_root_stem`, and by the same reading, with the same caution: the trunk's least and
  greatest u start from the largest f64 and its negative, and the seam's samples narrow them to
  f32. The faces are never empty there and every u is finite, so neither stand-in outlives the
  loop, but a compiler that cannot rule the empty path out folds the narrowing of the largest f64.
  They start from the infinities instead, which narrow to themselves; nothing a run can reach
  changes. Unverified on MSVC.

- **2026-12-30, `scatter` on `msvc-release`: a compiler fault, mended at the interface.** The one
  test left red was the hosted toolset (14.52.37025) passing a by-value tile coordinate wrongly:
  a negative x took z with it. Found by building `engine_scatter_tests` alone on a branch of its
  own with prints in the failing case, four runs of about 25 minutes; the placer takes its tile by
  reference now ([the page](../experiments/msvc-ob2-avx2-miscompile.md#a-second-fault-msvc-1452-loses-half-of-an-eight-byte-aggregate-passed-by-value)).

- **2027-01-01, C1001 in two of `water`'s tests** (`msvc-release`, toolset 14.52.37025; main's own
  run stops on the same two). `decal_bed_tests.cpp` and `wet_slab_tests.cpp` each hand
  `wet_surface_reference::term`'s result straight to `under_water` in one expression, and the
  optimizer's back end stops with an internal compiler error in the function that holds it (the
  line it names is the statement after). Five forms were compiled on the hosted runner: the two
  calls as two statements, and the same with the porosity hidden from constant folding, stop it
  the same way; the pair behind a function that is not inlined compiles, as does that function
  or the whole file with optimization off. The tests call the pair through
  `systems/water/tests/wet_twin.h`'s out-of-line helper; the values are the same. What in the
  inlined pair stops the optimizer is not established.

- **2027-01-01, `engine_cli`'s conifer parity case** (`msvc-release` and `msvc-debug`; main's run
  stops at the C1001 above before it). "content build: content.build builds a conifer that bakes
  its pack's needles" compares the two hosts' containers, and they differed in 102 bytes of 666124:
  the recorded source path, `RUNNER~1` by one host and `runneradmin` by the other, and the hash over
  it. Each host agreed with itself. It is the palm case's finding again: the case, new on main, made
  its repository under the scratch directory as spelled, not through `repository_under`, which
  names it as the system does. It does now.

Not mended, because no compiler named them and reading cannot tell which of them one would: the
same stand-in, an f64 of `1e300` or the largest f64 under a minimum, is written in some fifty more
places (the wind field's boxes, the channels' profile, the village, the caves' passage, the
impostors, the renderer's wind places and water). Which of them compiled on that run the
annotations do not say; a C4756 named at a function's first line on a later one is this shape
first.
## What a red job turned out to be

One entry a cause, newest last: what the job said, what it was, the mend or the proposal, and what
verified it.

- **2026-12-22, the lock's create-new left an empty lock file behind (roadmap T385; found while
  reading the next entry, not seen red).** Off Windows .NET opens a file and only then asks for an
  advisory `flock`, an exclusive one for `FileShare.None`; a reader's shared one that lands between
  the two makes the open throw with the file already made. `Invoke-CreateMachineLock`
  (`tools/lib/MachineLock.psm1`) asked for `FileShare.None`, every waiter reads the lock four times
  a second, and the file a refused create left is empty and nobody's: "being written" to every
  reader until it is a minute old, so the lock is stuck for a minute, then broken by the head of
  the line. Shown here on Linux, PowerShell 7.4: one creator beside three reader processes for 38 s
  left its file behind in 3,195 of 2.3 million creates, and in none of 1.7 million with a shared
  mode; an empty lock file put in the way of the case below holds it for 60 s. The mend: off Windows
  the create asks for the lock every reader asks for, which none can refuse, and create-new alone
  decides who has the file; Windows keeps `FileShare.None`, where the mode is the open's own, and
  nothing ran there. Verified by the new check in `tools.machine_lock`, "a create beside three
  readers always gets the file it made": three runs before the mend failed it (17, 11 and 16 of
  about 5,000 creates left a file), three after passed (0 of about 5,500 each).
- **2026-12-22, `tools.machine_lock` red once on `linux-gcc-release` (the run at `4e6965f0f`; green
  on the two runs before): "a holder that releases and asks again goes behind the one that was
  waiting (120 s)", the test failed after 227 s (roadmap T385). Not mended: what ended the case's
  first process is not known. The case says it now.** The case starts five `pwsh` processes: `again`,
  which holds the lock, lets go and asks again; `late`, which arrives while it holds; and the
  command of each of the three holds. It waited up to 60 s for `again`'s first hold to write its
  line, started `late` whether or not it had, waited up to 60 s for a line of exactly one ticket,
  whoever's, and then up to 120 s for each process to end. What the job's log holds: no line of the
  case but the failure; the three-waiter case before it at 11 s and the build-lock cases after it
  at 11 s and 4 s, against 5 s, 5 s and 2 s on an idle machine, so the runner was about twice as
  slow as one and not stalled; `ctest` ran eight tests at once on its four processors. What was
  run here (Linux, four processors, PowerShell 7.4), the case alone as it stood:

  | Beside it | Runs | Failed | The case's seconds |
  |---|---|---|---|
  | nothing | 3 | 0 | 4 to 5 |
  | 16 busy loops | 12 | 0 | 24 to 39 |
  | the tree's own `pwsh` tests through `ctest -j8`, over and over | 17 | 0 | 20 to 42 |
  | six copies of itself and six busy loops | 72 | 0 | not kept |
  | `again` made to end at once | 1 | 1 | 120.2, the order file holding `late` alone |
  | `again` made 70 s late | 1 | 1 | 120.8, all three lines, out of order |
  | an empty lock file in the way (the entry above) | 1 | 0 | 66.5 |

  So load did not fail it in 104 runs, with every process start five to ten times slower than
  alone and no wait within a factor of four of its bound; the line's rule held in every one; and
  the one way found to 120 s and a failure is both 60 s waits running out with nothing left to
  wait for after them, which is `again` gone without ever holding the lock and `late` served
  alone. A slow `again` ends later than that by its last command's start, and a stuck lock passes.
  The fault is therefore neither the line nor the length of a wait; it is that the case went on
  without its premise and could not say so, and whatever `again` printed went with the scratch
  directory. The mend is to the test only, and no bound moved: `late` starts once `again` holds
  (its command's line in the order and its pid in the lock), `again` is let go once the ticket in
  the line is `late`'s own, a process that ends ends the wait for it, and a failure adds three
  lines that begin `FAIL`, which is what the annotations keep: which premise held and when, what
  was served, and each process's exit code and last words. Verified by making each process end at
  once in a copy of the test: the failure comes in 0 s and 3 s instead of 120 s and names the
  process, its exit code and its words; the test passed three of three through `ctest` beside
  eight busy loops (164 to 187 s) and three of three alone (64 checks). **Left open:** why `again`
  ended on the hosted run. The next red run of this case names it.
## What the sanitizer job found, 2026-12-22

Roadmap T385's second half, the two tests `linux-clang-asan` had failed since about 2026-11-05. Each
was reproduced with the preset on a Linux machine with no GPU (Clang 18.1.3), and each line says
what showed the cause and what verified the mend.

- **`platform`, "address space: the C runtime's heaps report what they committed and handed out"**
  (`CHECK( heaps.committed > 0 )` read 0). The platform code's, not the test's: under
  AddressSanitizer every `malloc` is the sanitizer's allocator, and `heap_totals` went on asking
  glibc's `mallinfo2`, which the runtime does not intercept (it intercepts `mallinfo` alone) and
  which therefore describes glibc's own heap, one nobody allocates from: arena, mmapped and in-use
  bytes all 0 beside 317 MB the sanitizer's allocator had mapped, by a probe that held a 300 MiB
  block. The subject exists under a sanitizer and has a supported interface, so the mend is to ask
  it: `__sanitizer_get_heap_size` and `__sanitizer_get_current_allocated_bytes`
  (`<sanitizer/allocator_interface.h>`) in an AddressSanitizer or ThreadSanitizer build
  ([platform](../subsystems/platform.md#where-the-commit-is)). A second case holds the figures to
  the heap in use, on Linux: 8 MiB taken from `malloc` shows in what is handed out and leaves it
  when freed. Verified: `engine_platform_tests` under `linux-clang-asan` 32 of 33 cases before
  (that one check), 34 of 34 after with no sanitizer report; the same 34 in `linux-clang-debug`
  and `linux-gcc-release`. MSVC's AddressSanitizer keeps the Windows half, `HeapSummary`, unread here.
  The ThreadSanitizer half is held by a probe compiled with `-fsanitize=thread` alone (the same
  zeros from `mallinfo2`, the same 317 MB from the interface); the suite was not run in that preset.
  **2027-01-01, superseded:** main mended the same case its own way (roadmap T535): in a sanitizer
  build off Windows `heap_totals` asks nothing and reports the allocator replaced, with no figure.
  This branch takes main's form and drops the interface calls; the second case stays, and checks
  nothing in a sanitizer build.
- **`renderer.3`, AddressSanitizer stack-use-after-scope, annotated under "world tiles: a rebuild
  of what changed draws what a whole build draws"**. That case passes (23 s under the sanitizer);
  the fault is five cases on in the same file, in the test and not in the renderer: "world tiles:
  derive far spacing from measured error at every level's start" called
  `set.build(grid_desc(), ...)`, and `TerrainTileSet::build` keeps the descriptor's address, as its
  header says. The temporary ended with that statement and the next, `check_tiling`, read it
  through the set: the report's read is `holes_of` (`terrain_tiles.cpp`) under `far_tile`,
  `chunk_spec` and the test's `tiling`, and the dead variable the temporary of the line that
  called `build`. Undefined in every build, and silent without the sanitizer because the dead slot
  still held the descriptor's bytes; no shipped caller hands `build` a temporary. The test names
  the descriptor before the set now. Verified: the file's 18 cases under `linux-clang-asan`, the
  report before and none after, and in `linux-clang-debug`; then the whole of
  `engine_renderer_tests` under the sanitizer with no device, 926 cases passed and no report.
  **The annotation named the wrong case**: the reading step heads a sanitizer's headline with the
  last `TEST CASE:` line the log holds before it, and doctest prints that line only for a case
  that said something, so a report from a silent case is filed under an earlier one. The report's
  own frames name the file and line; read those.
- **The interface that let it happen** takes no temporary now: `TerrainTileSet::build` has a
  deleted overload for an rvalue descriptor
  ([renderer](../subsystems/renderer.md#ground-to-the-horizon)), so the
  test's old line is an error ("call to deleted member function 'build'", shown by compiling it)
  and not a read of a dead object. Verified by building every caller in `linux-clang-debug`: the
  renderer, its tests and `doc_scene`'s tests.

## What the Windows suite said once it built, 2026-12-22

The run on the branch that carried the mends above was the first in which `msvc-debug` and
`msvc-release` reached their tests since mid-November. One entry a cause. **Nothing here ran on
Windows**: each mend was made and checked on Linux, and the next hosted run accepts or rejects it.

- **`tools.affected` (two checks, "the tree's CTest files list its tests and ninja its targets" and
  "every target the tree's 0 module tests … run") and `tools.test_costs` (the two T283 checks of a
  scratch configure), both presets: one cause, the image's CMake.** From 4.4 CMake writes a test's
  name in `CTestTestfile.cmake` quoted, `add_test("r.1" …)`, and an argument holding a backslash
  as a bracket argument, `[[--source-file=*/a.cpp,*\a.cpp]]`; up to 4.3 it wrote the name in
  brackets, `add_test([=[r.1]=] …)`, and every argument quoted. Shown here with CMake 3.28.3,
  4.2.1, 4.3.0, 4.4.0 and 4.5.1 over one scratch project, the first three writing the old form and
  the last two the new. Four readers knew the old form alone and read a tree of the new as holding
  no test: `Get-CTestCommands` (`tools/lib/Affected.psm1`), `tools/test-costs.ps1` under
  `-Predict` and under `-Whole`, and `tools/after-gate.ps1`'s list of parted tests; the two T283
  checks looked for the bracket spelling in the file a configure wrote. Both failures were
  reproduced on Linux by handing the tests CMake 4.5.1 (`tools.test_costs` the same two checks,
  `tools.affected` over this tree configured by it the same two), and both pass after:
  `tools.test_costs` with 3.28.3, 4.3.0 and 4.5.1, `tools.affected` over the tree as 4.5.1
  configured it. The readers take either form now, and the T283 checks ask whether the test is
  registered, whichever way the name is spelt. Each reader has a check on lines of the new form:
  those of `tools.affected` and `tools.test_costs` were seen to fail without the mend, and
  after-gate's is its scenario's fixture, whose first parted test is now written the new way
  (`tools.gate_scenarios`, registered on `msvc-debug` alone; run here by hand, passing). That the image's CMake is 4.4 or later is a reading: the log
  names no version, and says "Building for: Visual Studio 18 2026", a generator CMake has from
  4.2. That line is not the cause: a scratch configure that names no generator takes the image's
  default, a multi-configuration one, and the two checks hold under it as under Ninja.
- **`tools.gate_scenarios`, four after-gate checks (`msvc-debug`, the one preset that registers
  it): the runner has nobody to commit as.** The four are the ones in which `tools/after-gate.ps1`
  commits on the scratch `main`: the fold of the raises, the cost rows, the cost commit a hook
  refuses (the refusal's text ran over several lines, which the check's pattern does not span) and
  the `-Push` that needs both commits made. The test's own git commands carry an identity on
  their command line; after-gate's do not, and should not, since on the coordinator's machine it
  commits as its user. A hosted runner sets no `user.name` or `user.email` (the checkout's only
  setting is a `safe.directory`), and Git for Windows does not make one up. **A reading, not seen
  in the log**, which prints none of after-gate's words; simulated here on Linux by running the
  scenarios with an empty global configuration and `user.useConfigOnly`, where the same four
  checks failed, and one more that on Windows expects the exit code the simulation gave. The
  fault is the test's assumption about the machine, so the mend is the test's: the scratch `main`
  is given an identity in its own configuration, as the test's own commands have one. Under the
  same simulation the four pass after it. Each of the four now prints after-gate's own lines when
  it fails, so a second red run says why. On Linux the scenarios are not registered and seven
  occupancy checks and the hook's case fail for reasons of their own (a hook file written with no
  execute bit is not run there); those were the same before and after.
  **Found on the way and not changed**: when the fold's commit is refused, after-gate leaves the
  fold staged on `main` and says so, and a second run finds no raise file, says "FOLD nothing"
  and, with `-Push`, pushes `main` without it; the cost table's refused commit is put back, the
  fold's is not. And its first line prints the changed files' names and the text `.Count)` where
  it means their number (`tools/after-gate.ps1`, the line that begins `"after `).
- **`cover` on `msvc-asan`: AddressSanitizer stack-use-after-scope at
  `domain/cover/tests/cover_tests.cpp`, the line `for (const f64 s : suitable().kind)`. The source
  is well-formed; the compiler is read as wrong.** `suitable()` returns a `cover::Suitability` by
  value and `kind` is its array of four `f64`. A range-for binds a reference to its range, here a
  member of a temporary reached by a member access, and the reference keeps the whole temporary
  for the loop ([class.temporary], the temporary "that is the complete object of a subobject to
  which the reference is bound", through "a class member access … where the left operand is one
  of these expressions"). The same job's Linux twin, `linux-clang-asan`, has never reported it,
  and nothing reported it here: the case passes in `linux-clang-debug`. The shape with a member
  of class type is in other loops (`meadow.tile().instances` in flora's sward tests,
  `device.verdict().degraded`, `policy->roles().roles`), and the ones that ran in that job passed,
  so what the compiler mishandles is read as the array member, which older versions of it also
  copied where the language keeps it in place. A reading: no MSVC here. The test names the
  result before the loop, which checks the same four numbers and is no longer the shape; nothing
  else was changed. The 28 loops of the shape the tree holds (`git grep` for a range-for whose
  range ends `).member)`) were not each read for an array member.
  Unverified on Windows.
- **`engine_cli.gpu` (`ops_tests.cpp`, two checks of "content.build builds the grid…") and
  `engine_cli` (`content_build_parity_tests.cpp`, `CHECK( same )` in both cases, "the two hosts'
  containers differ: 121868 and 121868 bytes"), all three presets: one cause, a temporary
  directory whose spelling is not the system's own name for it.** The runner's
  profile folder is spelled `RUNNER~1` there, the short form of `runneradmin`. The host admits a
  path through its roots and answers by the system's name for the file
  ([io](../subsystems/io.md), "Roots"), so it answered `…/runneradmin/…/grid.clusters` to a test
  that compared it with the `…/RUNNER~1/…` it had sent; the log's own values show the two. And a container records its source's path as the
  builder was handed it (`source_path`): `engine-content` hands the builder the path it was
  given, `engine-host` the one its roots admitted, so the two hosts' containers differed in that
  section, at the same size wherever the three letters between the spellings fit in the
  section's padding to 16 bytes. **Shown on Linux** by a temporary directory that is a link
  (`TMPDIR`): the same four checks failed, at the same lines, and by hand the two containers
  differed in the eight bytes of the header's hash and the four letters of the directory's name
  inside `source_path`, and in nothing else. **The fault is the tests' assumption**, not the
  hosts': both do what their pages say. The parity cases now make their repository under the
  scratch directory by the system's name for it, so both hosts are handed one spelling and the
  bytes are compared as before; the content.build case compares the answered path and the one
  asked for by the system's name for each, and its two checks that an answer never holds the
  host's directory look for that name as well as the spelling sent (they passed on the runner
  whatever the host answered). Verified here: the three cases through the link, red before and
  green after, and all 72 cases of `engine_cli`'s tests through the link after. Unverified on
  Windows, where `std::filesystem::canonical` is the call that has to write a short name out.
  **For the owner, not changed**: one manifest built by `engine-content` through a link or a
  short name and by `engine-host` gives two containers that differ in `source_path` and in the
  hash over it, with one build key. Whether `engine-content` should record the system's name too
  is a decision about the format's promise, not a mend.
- **`engine_editor` on `msvc-asan`, "the page with no viewport keeps its popups off the cell, and
  reconnects": the editor exited 1 with AddressSanitizer heap-use-after-free at the vendored
  `webview.h:3930`. The fault is the library's, shown by the report and its source; contained in
  `foundation/webview`.** The report's three stacks say it whole: the memory is the library's
  engine, allocated in `webview_create`; freed while its constructor unwound from the runtime's
  refusal (`ensure_ok`, `webview.h:4000`; the editor printed "the WebView2 runtime refused to make
  a web view"); and written at line 3930, the widget window's `WM_DESTROY`, under the editor's own
  `Window::destroy`. The constructor makes that child window, with the engine's address in it,
  before it asks the runtime, and nothing destroys it when the constructor throws
  ([webview](../subsystems/webview.md), "A view the runtime refuses"). The editor's order is
  right: it destroys the view, then its window. `msvc-debug` and `msvc-release` pass the same case
  with the same write, unreported. `Webview::create` now takes the windows a refused call left
  out of the parent before returning. **Windows-only code that no compiler here has seen**: the
  capability is off on Linux, so this commit is the one of the batch most worth a hosted run of
  its own, and it is separate so that it can be dropped. **Proposals, not applied**: the same
  mend in the library's constructor (destroy both windows before the throw leaves it), sent
  upstream or carried as a patch; and a look at why a runner with the runtime registered refuses
  the view, which the log does not say.
