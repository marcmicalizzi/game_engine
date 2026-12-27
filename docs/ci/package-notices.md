# The third-party notices a package carries

Three scripts send the engine's binaries to other people: `tools/package-tests.ps1` (the tests, for a
machine with no toolchain, [self-hosted runners](self-hosted-runners.md)), `tools/package-game.ps1`
(a playable build, [apps](../subsystems/apps.md#package-game-a-zip-somebody-else-double-clicks)) and
`tools/export-game-sdk.ps1` (the game author's SDK, [game authoring](../game-authoring.md)). The
binaries hold other people's code, and the licences
[ADR-0014](../adr/0014-apache-2-license-and-dependency-policy.md) allows mostly ask one thing back:
that the notice go with what is distributed. MIT asks it of "all copies or substantial portions", the
BSD licences name the binary form, and Apache-2.0 asks for the licence and for a `NOTICE` file where
the work has one. Until 2026-12-24 the two packages held none, not even the engine's own licence,
and the SDK held the list without the texts (roadmap T458).

All three now call one module, `tools/lib/ThirdPartyNotices.psm1`, and a package or an SDK without
its notices is not made.

## Where they are in a package

The same paths in both zips and in the SDK. The module is given the package's own folder and is the
only file that spells them: the exporter writes an SDK's and `package-game.ps1` reads them back
through it.

| Path in the package's folder | What |
|---|---|
| `LICENSE`, `NOTICE` | the engine's own, as they are in the tree. In a game's package they cover engine-view and not the game, whose licence is its author's; its `README.txt` says so |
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

- `third_party/LICENSES.md`, or the engine's own `LICENSE` or `NOTICE`, is missing;
- the record lists no component, has two works whose texts would share a folder, or has a row that
  does not say where its component's sources are or which file a ported work went into;
- a listed component this build has holds no licence text, an empty one, or none under a licence its
  row names; where the row says "A plus B", each needs its own;
- a component is on disk, fetched or vendored, that the record does not list. A folder left in
  `_deps` by a dependency that is gone counts: delete it;
- a ported work's source no longer holds its notice;
- the build cannot be read: no `CMakeCache.txt`, no component found at all, or sources that came from
  the Linux container's shared fetch cache, which leaves no trace of where they were
  (`tools/ci/fetch-cache.cmake`).

A file that cannot be read stops the script. The module only reads the tree: it writes over nothing,
and refuses a folder that has any of these files already.

## The SDK

`tools/export-game-sdk.ps1` collects the notices before it touches `-Out`, and the same faults
refuse the export:

- **the folder** is not made, and an SDK already at `-Out` stays whole, with `-Force` too: it is
  removed only once every text is found, and only where it carries an export's mark
  ([game authoring](../game-authoring.md#the-sdk-a-folder-three-commands)), which one exported before
  2026-12-25 does not;
- **the `-Zip`** is not written, and one already there stays as it was, with `-Force` too.

The notices are then the first thing written after the mark, and `sdk.json`, the file by which `new-game-repo.ps1`, a
game's scripts and `package-game.ps1` know an SDK, is written after all that a package is made from. An
export that stops between the two for another reason leaves a folder without it, which is not taken
for an SDK, and so does a `-Force` that cannot remove all of the old one (a program still running from
it), since `sdk.json` is removed first. The mark is removed last, so the next `-Force` finishes the job.

An SDK has no build to collect from, so `package-game.ps1` run from one copies the SDK's own notices,
checked against their `index.json` before and after. The exporter puts the module in the SDK's
`tools/lib/` for that. **An SDK with no `third_party/licenses/` is an older one, and its own
`package-game.ps1` still makes a package without the notices**: nothing here reaches it, so export it
again before packing from it. This tree's `package-game.ps1` in such a folder refuses.

## What it does not see

- A notice in a source that is not C or C++, or in a comment that does not use the licence's usual
  first sentence.
- Whether a text is the right one beyond its licence family; `tools/license-check.ps1` holds the
  licence files at the top of each component's sources to the record
  ([what to run](what-to-run.md#licences)).
- Which licence was chosen. Every text found goes in, so a component that offers a choice, or holds a
  part that does, brings the text of each alternative, one ADR-0014 would refuse included; the
  record's License cell says what the component is used under.
- Content. A material pack and the sample models carry their own `LICENSES.md` in their folders.

## Testing

`tools/package-notices.Tests.ps1`, under CTest as `tools.package_notices`: the rules and the three
scripts over fixture trees in its own scratch directory, then this tree's record and ported sources.
The exporter is run there up to its scenes, since a whole export starts engine-view, and a package is
made from what it wrote; `tools.game_sdk` ([game authoring](../game-authoring.md#testing)) has the
whole export from a build, the package made from it, and an export refused.
Each component's own text is in a build's fetched sources, so that half needs one, and CTest passes
its own:

```powershell
pwsh tools/package-notices.Tests.ps1 -BuildDir build/msvc-release
```

Without `-BuildDir`, and in the Linux container, it says that this half was not read. **Run on
`msvc-release` on 2026-12-25**: every component's text was found, 24 works in 97 files, 0.6 MB, in 134 s
beside other builds, so an upper bound. What they add to the zip itself was not read.
