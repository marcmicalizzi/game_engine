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

## The cause, to be proven

**Measured: where the misses are. Not yet proven: why.** The definitions were set on whole test
targets, so every source of a target had the checkout's path on its compile line whether it read it
or not. ccache's `base_dir` rewrites the paths of sources and include directories and not the inside
of a `-D` value, so the line differs in every checkout and ccache's *direct* mode, which hashes the
compiler's options, cannot match.

That alone does not explain a miss. ccache then falls back to its *preprocessor* mode, whose key
leaves `-D` out, because a definition that matters shows in the preprocessed text (ccache 4.14.1's
manual, "The preprocessor mode"). On the Linux GPU server it does exactly that: a source that does
not expand the macro misses the direct mode and hits the preprocessed one, 122 of 1,521 compiles
([remote Linux](remote-linux.md#the-compiler-cache), 2026-10-20). On Windows the same sources missed
both. Something in the preprocessor mode's key therefore differs between two checkouts under
`cl.exe`, and it is not known what. The libraries' hits, by whichever mode, show that a compile line
without the path is served there.

The proof is two checkouts at one commit, one test source that names no path, and ccache's own record
of what it hashed (`CCACHE_DEBUG=1`, which writes a `.ccache-input-text` file for each compile). The
cause holds if the second checkout's "DIRECT MODE" section differs from the first's in path-carrying
`-D` values and nothing else. If "COMMON" differs, or "DIRECT MODE" differs in anything else, the
cause is another one, and taking the paths off the line would not mend it.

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
  A source whose only use is a new `#if defined(X)` compiles without it instead of failing, so
  configure after adding one. The containers and the GPU server configure at every run.
- **The values are the same**, so `ENGINE_BUNDLE_ROOT` takes them over in a
  [test bundle](self-hosted-runners.md) as before, and
  [what an object's debug information names](local-linux.md#the-windows-half) is as it was: the
  checkout that compiled it first. More of the tests' objects are now such objects.

`build.test_paths` reads the build's `compile_commands.json` and fails when an engine target's
source has the checkout's path in a definition it does not read (`cmake/CheckTestPaths.cmake`;
`build.test_paths.self_test` runs its rule over lines written in it). `tools.build_tree` holds the
configure-again.
