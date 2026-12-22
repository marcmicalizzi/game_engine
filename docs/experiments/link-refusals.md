# T377: what the linker refused with LNK1236, read from the files

- **Question.** MSVC's linker now and then stops on one object with `fatal error LNK1236: corrupt or
  invalid COFF sections`, the build's repair compiles the object again, and the next build links.
  Is the object corrupt, and if not, what is it?
- **Answer, 2026-12-22.** No object kept so far is corrupt. The likely cause is the state of the
  incremental link (the `.ilk` and the old image) when an object inside a `/WHOLEARCHIVE` library is
  replaced. That is not proved: nothing was reproduced, built or linked for this page.
- **What follows for a contributor** is in
  [a corrupt object at the link](../ci/local-linux.md#a-corrupt-object-at-the-link): what the repair
  does, and how to read the `found.json` it writes.

## What was read

`tools/dev.ps1 build` moves a refused object and its library aside. The folders of eight repairs
between 2026-11-21 and 2026-12-21, in four build trees, held nine objects. Every one was read whole,
with its library; beside them the trees' `build.ninja`, `.ninja_log` and file times, and the build
log of 2026-12-21. Linker 14.51.36231.

What this does not cover: refusals in other trees, the 2026-12-18 one among them; a second refusal,
which left no folder; and the refused images themselves, whose names are kept for 2026-11-14 (one)
and 2026-12-21 (three) alone. The count is of repairs, so it is a floor.

| Repair | Preset | Object, in its library | Bytes | Sections | Compiled | Put in place | Library written |
|---|---|---|---|---|---|---|---|
| 11-21 00:49:45 | `msvc-debug` | `tissue`, schemas | 3,821,899 | 7,362 | 11-20 15:31:48 | 00:13:46 | 00:31:24 |
| 11-21 05:58:28 | `msvc-debug` | `collision_draw`, scene_collision | 2,630,567 | 1,645 | 05:56:19 | 05:56:19 | 05:58:21 |
| 11-24 00:50:58 | `msvc-debug` | `collision_draw`, scene_collision | 2,755,123 | 1,645 | 00:49:01 | 00:49:01 | 00:50:47 |
| 11-26 00:31:59 | `msvc-release` | `rock`, scatter | 1,627,761 | 1,167 | 00:09:17 | 00:31:45 | 00:31:46 |
| 11-28 04:14:04 | `msvc-debug` | `protocol`, audio | 1,211,249 | 686 | 04:09:38 | 04:09:38 | 04:10:07 |
| 12-05 07:17:36 | `msvc-debug` | `wind_field`, wind_field | 514,730 | 653 | 07:03:33 | 07:07:33 | 07:07:50 |
| the same | `msvc-debug` | `collision_draw`, scene_collision | 3,002,718 | 1,644 | 07:15:45 | 07:15:45 | 07:15:46 |
| 12-06 00:15:56 | `msvc-debug` | `drawn_tiles`, world | 1,094,535 | 344 | 00:15:28 | 00:15:28 | 00:15:31 |
| 12-21 21:23:26 | `msvc-debug` | `heightfield`, schemas | 969,843 | 934 | 21:10:45 | 21:10:45 | 21:10:51 |

"Compiled" is the time stamp in the object's header, "put in place" the file's write time.

## The bytes

- **Every object is whole.** The section table, each section's data and relocations, the symbol table
  and the string table lie inside the file, the string table ends at its last byte, and the symbols'
  section numbers and the COMDAT records are in range. None is `/bigobj`, and the largest section
  count is far under the ordinary format's limit.
- **Every library is whole**, and its member is the object byte for byte. No short write, then, of an
  object or of an archive.
- **The cache is not what they share.** Six of the nine were compiled on the spot: their time stamp is
  their file's write time to the second. The three the cache served (`tissue`, `rock`, `wind_field`)
  are whole by their tables; none was compared with a fresh compile of the same tree.
- **Compiled again, `heightfield` differs in two bytes**, both in its time stamp, and every other
  member of its library is the same at the same place. `tissue` differs from a later compile in
  1,149 bytes, which were not traced.

## What the nine share, and what they do not

- **All nine are members of a library linked `/WHOLEARCHIVE`.** Of 1,288 library objects in one debug
  tree 247 are (19 %). That is the share of objects, not of what a night's builds replace: the
  libraries that change most are whole-archive ones, and the exposure was not counted. Were they three
  quarters of it, nine of nine would happen about once in thirteen. A busy night's `.ninja_log` could
  count it.
- **None is an object linked directly**, though a test's own objects are replaced and linked again
  more often than anything, **and none is in an ordinary library**. (One of the two of 2026-11-02 was
  an object linked directly; its code may have been LNK1123, and nobody read its bytes.)
- **All were put in place 11 s to 36 min before the refusal.**
- **Not size, not sections, not generated code.** Among 1,234 library objects they rank 70th to 514th
  by size and 43rd to 679th by sections; two of the seven sources are generated.
- **Not debug alone.** `msvc-release` had one of the eight, and the merge gate's of 2026-11-14. Its
  tests link `/debug /INCREMENTAL` as debug's do. Its apps link `/INCREMENTAL:NO`, but only since
  2026-12-06 (T258), and none is known to have been refused since: eight images for sixteen days, a
  small control.

## The refused links of 2026-12-21

- **The library was not being written.** It was twelve minutes old at the first refusal. At the last,
  about 20 s after it was archived again, eight links were reading it and seven took it.
- **Memory was not short**: 414 GB of commit and about 22 GB of physical memory were free.
- **Three images were refused, all of one small family**: `engine_audio_tests` and
  `engine_audio_bench` in the first pass, `engine_audio_system_tests` after the repair. 88 images take
  the schemas, and 12 of those take the audio library too. In the first pass 24 other images of the
  schemas linked, three of the family; in the second 62 had linked before the refusal and 7 finished
  beside it, six of the family. If refusals fell evenly on the images that linked, the second and
  third would land in the first's family about once in sixty. The family was picked after the fact,
  so that is a pointer and no more; it points at something fixed in those images' state.
- **Each linked at its next attempt**, the last from a library nobody had rebuilt.
- **None printed the linker's "performing full link" message**, which it gives when it cannot use the
  `.ilk`.

## The images' creation times

An incremental link patches an image in place, so its creation time stays; an image made anew has a
new one, while its PDB keeps its own. Of 1,287 executables in eight debug and release trees, thirteen
were created more than two minutes after their PDB: ten of them within two minutes of a repair, one at
the link after the second refusal of 2026-12-21, and two release apps on the night they became
`/INCREMENTAL:NO`.

So **a refused link seems to leave no image**, and the next link of it is then a full one, by the
vendor's own list. The limits: no one has looked at a refused image (`found.json`'s `image_left`
will tell); Windows gives a file made again within about 15 s its old creation time (from secondary
sources), so thirteen is a floor, and the repair of 2026-11-21 05:58 shows none; and any failed link
may remove its image, so this says how the next attempt differs, not why the first failed.

## The causes, ranked

1. **The incremental link's own state: likely.** For it: whole objects, whole-archive members alone,
   an image that links when linked again, and [the sward's build notes](grass-sward.md), where
   compiling the objects again was not enough for every image and clearing the `.ilk` files alone
   completed the links, in a tree with no compiler cache. Against it: nothing reproduces it, and most
   incremental links of the same library pass. Two readings of the same evidence put it at two in
   three to three in four, and at four in five.
2. **A read that fails under load: not excluded.** For it: refusals come while several large links
   run. Against it: the memory free on 2026-12-21, the seven links that read the same library
   unharmed, and the sward's notes.
3. **A short write, or an archive racing its reader: ruled out for these nine** by the bytes and the
   times.

Not ranked, for want of evidence:

- **A defect of this linker version.** It has been on the machine since 2026-06-02, five months before
  the first sighting (2026-11-02), so its arrival alone does not explain the start. The vendor's issue
  tracker was not searched; the same tree refused under another toolset would rule it out.
- **A filter driver on a file just written** (a real-time scan, an indexer). The same images refused in
  independent trees would rule it out; only a trace taken at a refusal would rule it in.
- **A member that shares its file name with another object of the image.** Only `protocol` and `rock`
  of the seven sources have a namesake, so it is not this.

LNK1107 is a separate fault, seen on one library (2026-11-14, refused twice), and unexplained.

## What would tell them apart

- **The names of the refused images in independent trees**, for one object on one night. The same
  names mean a fixed state; different names bring load back.
- **`found.json` at the next refusal.** `whole_link` true, or `linked_before` false, ends the first
  cause: there was no incremental state. `image_left` true with `linked_alone` true is evidence
  against it too.
- **Tests linked `/INCREMENTAL:NO` in a busy tree for some weeks.** The first cause predicts none.
- **The `.exe`, `.ilk` and `.pdb` saved before a build that replaces such an object.** Put back after a
  refusal and linked again, the first cause predicts the same refusal every time.

## What the vendor documents

Read on 2026-12-22. LNK1236 has no page and is not in the linker's error index. LNK1107 is a file the
tool could not read, corrupt or of the wrong type. The `/INCREMENTAL` page lists what makes a link a
full one, a missing `.ilk` or image among them. For the 2015 linker one article says that it might not
handle incremental linking correctly with `/WHOLEARCHIVE`; the error there is another one,
[LNK1000](https://learn.microsoft.com/en-us/previous-versions/troubleshoot/visualstudio/cpp/language-compilers/lnk1000-error-wholearchive-switch).

## Earlier looks

T140 (2026-11-14) looked for about forty minutes, before any file had been kept:

- **Not two writers of one object.** Each of that day's four objects has one edge in `build.ninja`, and
  their object directories differ.
- **The gate's library was good a minute later.** Its second attempt linked `engine_doc_tests` from the
  same `engine_schemas_impl.lib`, which Ninja had not rebuilt.
- **The cache's statistics showed nothing**: 27.9 GB of its 30, 139 errors in 874,717 calls, 132 of
  them "input file modified during compilation" and 7 unreadable inputs.

Its lead was a short write under memory pressure, which the files above rule out for LNK1236.
