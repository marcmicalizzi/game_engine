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
