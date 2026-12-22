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
  an engine assertion; and where there is none, the last words of the step or the test.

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
