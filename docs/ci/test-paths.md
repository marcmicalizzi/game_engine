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
