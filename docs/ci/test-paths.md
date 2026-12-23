# The paths a test is compiled with

A test knows the executables it starts and the files it reads as absolute paths that CMake gives it
as compile definitions: `ENGINE_SOURCE_DIR`, `ENGINE_APP_PATH`, `ENGINE_HOST_PATH` and their kin,
read through `tests/support/test_paths.h`. This page is about what those definitions cost
[the compiler cache](local-linux.md#the-compiler-cache), which every checkout of the machine shares
(roadmap T395).

## What was measured

On 2026-12-21, from ten checkouts' build logs of one night on Windows, ccache on in each:

- 2,495 of the night's 3,258 misses, 28,633 s of compiling, were in sources that never name one of
  those macros. How many of the 2,495 were a library's was not counted apart.
- 223 test sources were compiled in all ten checkouts.
- In one checkout, whose changes touched none of them, 318 of 323 such test objects missed, while
  21 of 269 library objects did.

So a library's object is served to the next checkout and a test's is compiled again in each.

## The cause, proven

The definitions were set on whole test targets, so every source of a target had the checkout's path
on its compile line whether it read it or not. ccache's `base_dir` rewrites the paths of sources and
include directories and not the inside of a `-D` value, so the line differs in every checkout and
ccache's *direct* mode, which hashes the compiler's options, cannot match.

**The proof was to take the definition off and look** (2026-12-22, ccache 4.14.1, `msvc-debug`). Two
checkouts at one commit compiled each source below in turn, in cache namespaces of their own, and
ccache's own record of each compile (`CCACHE_DEBUG=1`, `CCACHE_STATSLOG`) said what the second got:

| Source | As the build compiled it | With the path's `-D` taken off |
|---|---|---|
| `systems/renderer/tests/accumulation_tests.cpp`, names no path macro | miss | direct hit |
| `foundation/input/tests/input_tests.cpp`, names no path macro | miss | direct hit |
| `core/math/tests/math_tests.cpp`, a test target with no path | direct hit | |
| `foundation/input/src/action_map.cpp`, a library's source | direct hit | |

In what was hashed for the direct mode the two misses differ in one argument,
`-DENGINE_SOURCE_DIR="<checkout>"`, and in nothing else. With the paths given to their readers, below,
the same four compiled as the build has them were four direct hits in the second checkout, and nothing
differed.

**A whole target, after the change** (2026-12-22, by a stats log of that build's own, so other builds on
the machine do not count): the second checkout built `engine_renderer_tests` once the first had. Of
the target's 113 sources 96 were direct hits, and the 17 that missed are the 17 that read a path.

**Why the *preprocessor* mode did not serve them either.** ccache falls back to it, and its key leaves
`-D` out, because a definition that matters shows in the preprocessed text (ccache 4.14.1's manual,
"The preprocessor mode"). In one checkout it does work under `cl.exe`: the input test compiled with the
definition and then without it was a preprocessed hit. Between two checkouts the preprocessed text
itself differs: `ENGINE_ASSERT` and doctest's macros expand `__FILE__`, and in what `cl.exe` wrote for
the hash a header's is its full path. All 60 differing lines of the input test and all 104 of the
renderer's are such literals. So on Windows a source that includes a header with an assertion is
served to another checkout by the direct mode or not at all, and one word that differs on its line
costs a compile. On the Linux GPU server the fallback does serve some, 122 of 1,521 compiles
([remote Linux](remote-linux.md#the-compiler-cache), 2026-10-20).

**What had indicated it**, from the same night's Ninja logs. They hold times and no hits, so
"served" here means a compile step of 2 s or less:

- 27 app sources are compiled twice in a checkout: into the app, with no path on the line, and into
  the app's tests, with paths. Of 44 such pairs whose app copy was served, in nine checkouts, 43 had a
  tests' copy that was not. None of the 27 includes the test framework.
- Of the test objects that at least five of seven checkouts built, 304 of the 318 with a path on the
  line were slow in every one, and none of the 128 without. Both kinds include the test framework, so
  its use of `__FILE__` is not what sets them apart.
- A checkout that rebuilt at its own path was served both copies, so nothing in these compiles is
  uncacheable: what defeats them differs by checkout.

## Which sources get a path

**A source is compiled with the paths it names, and no others.** A definition is still declared where
it always was, on the test target; at the end of the configure
[`cmake/EngineTestPaths.cmake`](../../cmake/EngineTestPaths.cmake) takes each one whose value is an
absolute path (or a target's file) off every test and bench target and gives it to the sources of
that target that name the macro. The configure prints how many read one, and which definitions no
source reads. No test source changed for it, and a new definition needs nothing said about it.

- **What counts as reading**: the macro's name in the source's text, or in a test header it includes
  (beside it, in `tests/support/`, or in the target's own include directories), however deep. A
  comment counts, at the cost of a compile. `test_paths.h` itself is left out: it names the macros
  to explain them.
- **Why not one generated source with the paths in it**: the macros are joined to literals
  (`ENGINE_SOURCE_DIR "/content/input-logs"`), tested by `#if defined(...)` and used in constants, so
  a string from another object would have meant editing about 140 sources.
- **What it does not save**: a source that reads a path still compiles once in each checkout. Those
  were the other 763 misses of the night measured above. They are most of the end-to-end tests: every
  source of `engine_content`'s and `engine_cli`'s tests names one, but 17 of the renderer's 112 test
  sources and 2 of gfx's 65 files under `tests/`.
- **A source that starts to read one** in a tree configured before does not compile until the tree is
  configured again. `tools/dev.ps1 build` recognises the error by the names in
  `build/<preset>/test_paths.txt`, configures and builds once more (`Find-MissingTestPath` in
  `tools/lib/BuildTree.psm1`); a build run straight through `ninja` needs a `tools/dev.ps1 configure`.
  The containers and the GPU server configure at every run.
- **A test source that does not read one has it as a word**, `X=X_not_given_configure_again`, and not
  undefined. Many cases stand behind `#if defined(WALK_POC_PATH)`: with the macro undefined, a source
  that gained such a block after the last configure would compile without its cases and pass, in the
  merge gate's tree too, which is configured only when it has no `build.ninja`. With the word,
  `defined(X)` answers as it did when the whole target had the path, and any use fails to compile and
  is configured for as above. The word is the same in every checkout, so the cache is not disturbed.
- **The values are the same**, so `ENGINE_BUNDLE_ROOT` takes them over in a
  [test bundle](self-hosted-runners.md) as before, and
  [what an object's debug information names](local-linux.md#the-windows-half) is as it was: the
  checkout that compiled it first. More of the tests' objects are now such objects.

`build.test_paths` reads the build's `compile_commands.json` and fails when an engine target's
source has the checkout's path in a definition it does not read (`cmake/CheckTestPaths.cmake`;
`build.test_paths.self_test` runs its rule over lines written in it). `tools.build_tree` holds the
configure-again.
