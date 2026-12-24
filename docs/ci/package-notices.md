# The third-party notices a package carries

Two scripts send the engine's binaries to other people: `tools/package-tests.ps1` (the tests, for a
machine with no toolchain, [self-hosted runners](self-hosted-runners.md)) and `tools/package-game.ps1`
(a playable build, [apps](../subsystems/apps.md#package-game-a-zip-somebody-else-double-clicks)). The
binaries hold other people's code, and the licences
[ADR-0014](../adr/0014-apache-2-license-and-dependency-policy.md) allows mostly ask one thing back:
that the notice go with what is distributed. MIT asks it of "all copies or substantial portions", the
BSD licences name the binary form, and Apache-2.0 asks for the licence and for a `NOTICE` file where
the work has one. Until 2026-12-24 neither package held any (roadmap T458).

Both now call one module, `tools/lib/ThirdPartyNotices.psm1`, and a package without its notices is
not made.

## Where they are in a package

| Path in the zip's folder | What |
|---|---|
| `third_party/LICENSES.md` | the record, [as it is in the tree](../../third_party/LICENSES.md): every component, its version and its licence, and any notice quoted on the page itself |
| `third_party/licenses/<component>/…` | the component's own files, byte for byte, at their paths in its sources. The folder is the name the component is declared under, so two files called `LICENSE` never meet |
| `third_party/licenses/<component>/notices-in-source.txt` | the notices that stand only in a source's comment, each once, with the file it stands in |
| `third_party/licenses/index.json` | `engine.third_party.notices` 1: each component with its licence, its files and its state |

The path is the one the engine's `NOTICE` names. The `README.txt` a tester opens first points at it
in both packages, and `package.json` and `bundle.json` name the folder.

## Which texts go in

**Every component the record lists that the build fetched or the tree vendors**, and not only the
ones linked into what is shipped. doctest is in every test program and slangc in none, but no file in
the tree says which component ended up in which executable, and a list kept by hand would go wrong in
silence. A text too many costs a few kilobytes.

**The one narrowing is read from the build.** A preset with a capability off never fetches that
capability's dependency, so its text is nowhere to be found and its code is in no binary.
FetchContent writes a `FETCHCONTENT_SOURCE_DIR_<NAME>` entry into `CMakeCache.txt` for each dependency
a configure populates, and unpacks it into `_deps/<name>-src`. A listed component with neither is in
`index.json` as `not_in_this_build`, and the script prints its name. One with the entry and no
sources is a fault.

In a component's sources, a text is:

- a file anywhere under them named as a licence or a notice (`LICENSE`, `LICENSE.txt`, `LICENSE-MIT`,
  `COPYING`, `NOTICE`, `ThirdPartyNotices.txt`, `lua_LICENSE.txt`), or in a folder called `LICENSES`;
- a file the record's License cell names in backticks, which has to be there;
- a comment in a C-family source that holds a licence's grant, whole and as written. xatlas is why:
  by its row it carries two more works and a BSD solver inside one source file.

A component that comes inside another's checkout (miniz in tinyexr's, stb_image_write in stb's) has
the file its row names, or else that checkout's own. A work ported into an engine source (the
record's "Ported, not vendored") has its notice taken out of that source, where its licence asks for
it to stand. A component in the public domain and nothing else owes no text, and SQLite's archive
holds none; `index.json` says `public_domain`.

## What refuses a package

Exit 2, every fault named at once with the component and the folder it was looked for in, and nothing
written to `-Out` (a zip already there is an earlier run's):

- `third_party/LICENSES.md` is missing;
- a listed component this build has holds no licence text, an empty one, or none under a licence its
  row names; where the row says "A plus B", each needs its own;
- a component is on disk, fetched or vendored, that the record does not list. A folder left in
  `_deps` by a dependency that is gone counts: delete it;
- a ported work's source no longer holds its notice;
- the build cannot be read: no `CMakeCache.txt`, no component found at all, or sources that came from
  the Linux container's shared fetch cache, which leaves no trace of where they were
  (`tools/ci/fetch-cache.cmake`).

A file that cannot be read stops the script. The module only reads the tree: it writes into a folder
that did not exist, and refuses one that does.

## From an exported SDK

`package-game.ps1` also runs from an [exported SDK](../game-authoring.md), which has no build to
collect from. There it copies the SDK's own `third_party/` after checking it against its
`index.json`. **`tools/export-game-sdk.ps1` does not write the texts yet**: it carries `LICENSES.md`
alone, and not the module, so a package made from such an SDK is refused.

## What it does not see

- A notice in a source that is not C or C++, or in a comment that does not use the licence's usual
  first sentence.
- Whether a text is the right one beyond its licence family; `tools/license-check.ps1` holds the
  fetched licence files to the record ([what to run](what-to-run.md#licences)).
- Content. A material pack and the sample models carry their own `LICENSES.md` in their folders.

## Testing

`tools/package-notices.Tests.ps1`, under CTest as `tools.package_notices`: the rules and both package
scripts over fixture trees in its own scratch directory, then this tree's record and ported sources.
Each component's own text is in a build's fetched sources, so that half needs one, and CTest passes
its own:

```powershell
pwsh tools/package-notices.Tests.ps1 -BuildDir build/msvc-release
```

Without `-BuildDir`, and in the Linux container, it says that this half was not read. **It has not
been run on a built preset yet** (2026-12-24), so what the real sources yield, the size it adds to a
zip and the seconds it takes are not known.
