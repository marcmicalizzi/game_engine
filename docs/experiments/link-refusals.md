# T377: what the linker refused with LNK1236, read from the files

- **Question.** MSVC's linker now and then stops on one object with `fatal error LNK1236: corrupt or
  invalid COFF sections`. The build's repair compiles the object again, and mostly the next build
  links. Is the object corrupt, and if not, what is it?
- **Answer, 2026-12-22.** None of the forty objects kept is corrupt. The refusals follow what is being
  linked; load alone does not explain them. The likely cause is the state of the incremental link (the
  `.ilk` and the old image) after an object of a library, nearly always a `/WHOLEARCHIVE` one, is replaced.
  That is not proved: nothing was reproduced, built or linked for this page. It is not a bad state of a
  few images: [the logs of one night](#the-refused-images-by-the-build-logs-of-2026-12-21) name six
  whose links refused one object.
- **What follows for a contributor** is in
  [a corrupt object at the link](../ci/local-linux.md#a-corrupt-object-at-the-link): what the repair
  does, and how to read the `found.json` it writes.

## What was read

`tools/dev.ps1 build` moves a refused object and its library aside. In ten build trees, thirty-nine
repairs between 2026-11-16 and 2026-12-21 had kept forty objects; the tenth tree held none, and one
more folder (tree D, 2026-11-21 00:22:37) holds no file. Every object and its library were read whole.
In four of the trees (E, G, I and the tenth) the `build.ninja`, `.ninja_log` and file times were read
too. Of the night of 2026-12-21 the build logs were read as well: trees C, G and H, and a tree not among
the ten. Linker 14.51.36231.

What this does not cover:

- **The count is a floor.** The merge gate's tree is not in it, nor any tree since removed.
- **A second refusal in the same run leaves no folder**; one in a build started again does.
- **The refused images** are known by name for 2026-11-14 (one) and for the night of 2026-12-21 (eight)
  alone. The folders do not name them; a build's log does.

Times are local. "Compiled" is the time stamp in the object's header and "put in place" the file's
write time; a date is given where it is not the repair's. The trees are lettered by first appearance.

| Repair | Tree | Preset | Object, in its library | Bytes | Sections | Compiled | Put in place | Library written |
|---|---|---|---|---|---|---|---|---|
| 11-16 02:14:52 | A | `msvc-debug` | `protocol`, audio | 1,029,757 | 686 | 02:08:12 | 02:08:12 | 02:08:41 |
| 11-17 05:36:17 | B | `msvc-release` | `protocol`, schemas | 9,870,941 | 18,898 | 05:34:07 | 05:34:07 | 05:34:08 |
| 11-20 15:31:33 | C | `msvc-debug` | `tissue`, schemas | 3,821,899 | 7,362 | 11-19 21:12:36 | 11-19 21:12:36 | 15:20:56 |
| 11-20 22:07:01 | D | `msvc-debug` | `collision_draw`, scene_collision | 2,577,895 | 1,645 | 21:15:55 | 22:06:50 | 22:06:51 |
| 11-21 00:20:39 | C | `msvc-debug` | `tissue`, schemas | 3,821,899 | 7,362 | 11-20 15:31:48 | 11-20 15:31:48 | 00:15:48 |
| 11-21 00:26:18 | D | `msvc-debug` | `tissue`, schemas | 3,821,899 | 7,362 | 00:23:49 | 00:23:49 | 00:23:50 |
| 11-21 00:49:45 | E | `msvc-debug` | `tissue`, schemas | 3,821,899 | 7,362 | 11-20 15:31:48 | 00:13:46 | 00:31:24 |
| 11-21 02:33:46 | F | `msvc-debug` | `collision_draw`, scene_collision | 2,581,611 | 1,645 | 01:18:21 | 02:31:53 | 02:33:36 |
| 11-21 03:33:48 | B | `msvc-debug` | `collision_draw`, scene_collision | 2,627,774 | 1,645 | 03:27:49 | 03:27:49 | 03:32:53 |
| 11-21 05:58:28 | G | `msvc-debug` | `collision_draw`, scene_collision | 2,630,567 | 1,645 | 05:56:19 | 05:56:19 | 05:58:21 |
| 11-21 06:08:08 | F | `msvc-debug` | `collision_draw`, scene_collision | 2,581,615 | 1,645 | 06:06:23 | 06:06:23 | 06:07:55 |
| 11-21 07:05:15 | F | `msvc-debug` | `collision_draw`, scene_collision | 2,581,615 | 1,645 | 07:03:29 | 07:03:29 | 07:05:02 |
| 11-21 09:15:57 | F | `msvc-debug` | `collision_draw`, scene_collision | 2,581,623 | 1,645 | 09:14:27 | 09:14:27 | 09:15:50 |
| 11-22 01:33:25 | C | `msvc-debug` | `protocol`, schemas | 10,585,121 | 19,499 | 01:00:26 | 01:00:26 | 01:00:26 |
| 11-22 01:51:12 | D | `msvc-debug` | `collision_draw`, scene_collision | 2,664,979 | 1,645 | 01:49:21 | 01:49:21 | 01:51:06 |
| 11-22 02:08:02 | D | `msvc-debug` | `collision_draw`, scene_collision | 2,665,007 | 1,645 | 02:05:15 | 02:05:15 | 02:07:51 |
| 11-23 01:18:27 | C | `msvc-release` | `protocol`, audio | 1,120,146 | 439 | 01:18:16 | 01:18:16 | 01:18:16 |
| 11-23 02:30:42 | D | `msvc-debug` | `gpu_scene_micromaps`, renderer | 1,935,279 | 904 | 02:28:03 | 02:28:03 | 02:29:48 |
| 11-23 04:30:22 | B | `msvc-debug` | `collision_draw`, scene_collision | 2,748,950 | 1,645 | 04:25:20 | 04:25:20 | 04:27:04 |
| 11-23 22:40:42 | B | `msvc-debug` | `collision_draw`, scene_collision | 2,755,646 | 1,645 | 22:38:38 | 22:38:38 | 22:40:35 |
| 11-24 00:50:58 | G | `msvc-debug` | `collision_draw`, scene_collision | 2,755,123 | 1,645 | 00:49:01 | 00:49:01 | 00:50:47 |
| 11-25 23:56:04 | C | `msvc-debug` | `sky_provider`, sky | 1,089,780 | 863 | 21:45:50 | 21:45:50 | 21:45:50 |
| 11-26 00:31:59 | E | `msvc-release` | `rock`, scatter | 1,627,761 | 1,167 | 00:09:17 | 00:31:45 | 00:31:46 |
| 11-27 22:40:38 | B | `msvc-release` | `placement`, wetland | 2,143,487 | 2,125 | 22:34:51 | 22:34:51 | 22:35:02 |
| 11-28 04:14:04 | E | `msvc-debug` | `protocol`, audio | 1,211,249 | 686 | 04:09:38 | 04:09:38 | 04:10:07 |
| 11-29 23:45:42 | H | `msvc-debug` | `protocol`, schemas | 10,939,875 | 20,112 | 22:31:45 | 23:38:40 | 23:38:45 |
| 11-30 02:11:24 | B | `msvc-debug` | `collision_draw`, scene_collision | 2,905,545 | 1,645 | 02:09:22 | 02:09:22 | 02:11:09 |
| 12-01 00:38:04 | C | `msvc-debug` | `collision_draw`, scene_collision | 2,956,486 | 1,645 | 00:31:59 | 00:31:59 | 00:36:59 |
| 12-01 21:25:07 | F | `msvc-debug` | `protocol`, schemas | 10,984,555 | 20,191 | 21:11:40 | 21:11:40 | 21:11:41 |
| 12-01 21:27:44 | F | `msvc-debug` | `protocol`, schemas | 10,984,555 | 20,191 | 21:25:19 | 21:25:19 | 21:25:20 |
| 12-05 07:17:36 | G | `msvc-debug` | `wind_field`, wind_field | 514,730 | 653 | 07:03:33 | 07:07:33 | 07:07:50 |
| the same | G | `msvc-debug` | `collision_draw`, scene_collision | 3,002,718 | 1,644 | 07:15:45 | 07:15:45 | 07:15:46 |
| 12-06 00:15:56 | I | `msvc-debug` | `drawn_tiles`, world | 1,094,535 | 344 | 00:15:28 | 00:15:28 | 00:15:31 |
| 12-07 01:17:11 | F | `msvc-release` | `protocol`, schemas | 13,747,074 | 26,299 | 01:04:42 | 01:04:42 | 01:04:47 |
| 12-10 02:11:43 | B | `msvc-debug` | `collision_draw`, scene_collision | 3,001,144 | 1,644 | 02:09:28 | 02:09:28 | 02:09:28 |
| 12-12 22:10:05 | C | `msvc-debug` | `collision_draw`, scene_collision | 3,015,513 | 1,644 | 21:56:33 | 22:09:45 | 22:09:46 |
| 12-17 01:36:34 | C | `msvc-debug` | `collision_draw`, scene_collision | 3,026,957 | 1,644 | 01:34:25 | 01:34:25 | 01:34:25 |
| 12-21 21:16:17 | H | `msvc-debug` | `synthetic_blocks`, ruins | 1,240,088 | 1,448 | 12-20 23:08:36 | 12-20 23:10:45 | 21:11:33 |
| 12-21 21:23:26 | G | `msvc-debug` | `heightfield`, schemas | 969,843 | 934 | 21:10:45 | 21:10:45 | 21:10:51 |
| 12-21 21:38:10 | C | `msvc-debug` | `heightfield`, schemas | 973,603 | 934 | 21:23:18 | 21:23:18 | 21:23:43 |

Twelve sources in ten libraries; five of the repairs are in `msvc-release`.

## The bytes

- **All forty objects are whole.** The section table, each section's data and relocations, the symbol
  table and the string table lie inside the file, and the string table ends at its last byte. None is
  `/bigobj`, and the largest section count is well under the ordinary format's limit. For the nine of
  trees E, G and I the symbols' section numbers and the COMDAT records were read too, and are in
  range; for the other thirty-one they were not.
- **All their libraries are whole**, and the refused member is the object byte for byte. No short
  write, then, of an object or of an archive.
- **The cache is not what they share.** Thirty-two of the forty were compiled on the spot: their time
  stamp is their file's write time. The other eight the cache served, and it checks an entry's
  checksum when it reads it. One of the eight, tree E's `tissue`, is the object tree C had compiled,
  byte for byte, and tree C refused the same bytes 29 minutes earlier, so there the cache was not at fault.
- **Compiled again, an object is the same but for its time stamp**, where that was compared: tree G's
  `heightfield`, tree F's `protocol` of 12-01, tree C's `tissue` of 11-20. Tree E's `tissue` differs
  from a later compile there in 1,149 bytes, which were not traced.

## What they share, and what they do not

- **Thirty-nine are members of a library linked `/WHOLEARCHIVE`; one is not** (`gpu_scene_micromaps`,
  in the renderer's ordinary library). So whole-archive is not needed for a refusal. The share looks
  decisive and is not, because the forty are not independent: one source reaches every tree on the
  same night. By source it is 11 of 12, by library 9 of 10. The libraries that change most are
  whole-archive ones, and the exposure was not counted; were they three quarters of it, 11 of 12 would
  happen about once in six and 9 of 10 about once in four. Of 1,288 library objects in one debug tree
  247 (19 %) are in such a library. A busy night's `.ninja_log` could count the exposure.
- **None is an object linked directly**, though a test's own objects are replaced and linked again
  more often than anything. (One of the two of 2026-11-02 was an object linked directly; its code may
  have been LNK1123, and no reading of its bytes is recorded.)
- **Most were new, and a replaced object is not needed either.** Thirty-six were put in place 11 s to
  36 min before the repair. Four were older: `sky_provider` 2 h 10 min, `tissue` 8 h 49 min and
  18 h 19 min, `synthetic_blocks` 22 h 6 min. The last three were unchanged members of a library
  written 5 to 11 minutes before, so another member had been replaced and the linker named one that
  had not.
- **Not size, not sections, not generated code.** They run from 0.5 to 13.7 MB and from 344 to 26,299
  sections, and most are not generated.
- **Not debug alone.** The five in `msvc-release`, and the merge gate's of 2026-11-14, are in a preset
  whose tests link `/debug /INCREMENTAL` as debug's do. Its apps link `/INCREMENTAL:NO`, but only
  since 2026-12-06 (T258), and none is known to have been refused since: eight images for sixteen days, a small
  control. The release repair of 2026-12-07 01:17:11 came nine minutes before that change's commit
  time. Whether its tree already held the change, and which image it was, the folder does not say.

## What ten trees show that one cannot

- **The same source is refused in independent trees on one night.** `tissue` on 2026-11-21 in three
  trees within thirty minutes (C, D, E), in two of them as the same bytes. `heightfield` on 2026-12-21
  in two (G, C) 15 minutes apart, each its own compile, and by the logs in a tree not among the ten
  about two hours later. `collision_draw` on the night of 2026-11-20 in four (D, F, B, G).
- **An object the repair had compiled was refused again, twice for certain and likely a third time.**
  `protocol` in tree F on 12-01, two minutes after it was compiled again; `tissue` in tree C, compiled
  by the repair of 11-20 15:31 and refused nine hours later; and `tissue` in tree D, if the
  empty folder of 00:22:37 was its first refusal. In the first two the object is the same
  as the one before it but for the time stamp. So compiling it again is likely not what makes the next
  link pass.
- **A few sources carry most of it.** `collision_draw` is 18 of the forty, in five trees; the schemas'
  `protocol` 6, `tissue` 4, audio's `protocol` 3, `heightfield` 2, and seven others one each.
- **The dates cluster.** The repairs fall on eighteen nights. Eleven of the thirty-nine are in the
  twenty-four hours from noon on 2026-11-20, in six trees; three are on the evening of 2026-12-21, in
  three trees within 22 minutes.
- **The other presets say little.** Of six trees looked at, all hold an `msvc-minimal` build folder,
  five an `msvc-no-ecs` and one an `msvc-asan`, and none of those holds a repair. They are built far
  less often, and they are not spared: the logs show a repair in `msvc-no-ecs` and one in
  `msvc-minimal` on 2026-12-22, at 00:30:41 and 01:12:15, in a tree not among the ten.

## The refused links of 2026-12-21, in tree G

- **The library was not being written.** It was twelve minutes old at the first refusal. At the last,
  about 20 s after it was archived again, eight links were reading it and seven took it.
- **Memory was not short**: 23.2 GB of physical memory at the build's start and 414.5 GB of commit at
  the repair.
- **Three images were refused, all of one small family**: `engine_audio_tests` and
  `engine_audio_bench` in the first pass, `engine_audio_system_tests` after the repair. 88 images take
  the schemas, and 12 of those take the audio library too. In the first pass 24 other images of the
  schemas linked, three of the family; in the second 62 had linked before the refusal and 7 finished
  beside it, six of the family. If refusals fell evenly on the images that linked, the second and
  third would land in the first's family about once in sixty. The family was picked after the fact,
  so that is a pointer and no more, and the rest of the night does not bear it out: tree C's refusal
  was of one of the same three, but a tree not among the ten refused the object in three images outside
  the family.
- **Each linked at its next attempt**, the last from a library nobody had rebuilt.
- **None printed the linker's "performing full link" message**, which it gives when it cannot use the
  `.ilk`.

## The refused images, by the build logs of 2026-12-21

A row is one build's pass; the time is the kept folder's where there is one. "Other" is a tree not
among the ten, the same one each time.

| When | Tree | Preset | Object | Images refused | Their next attempt |
|---|---|---|---|---|---|
| 12-21 21:16:17 | H | `msvc-debug` | `synthetic_blocks` | `engine_ruins_bench` | linked after the repair |
| 12-21 21:23:26 | G | `msvc-debug` | `heightfield` | `engine_audio_tests`, `engine_audio_bench` | both linked after the repair |
| the same build, after the repair | G | `msvc-debug` | `heightfield` | `engine_audio_system_tests` | linked at the next build, the library not rebuilt |
| 12-21 21:38:10 | C | `msvc-debug` | `heightfield` | `engine_audio_system_tests` | linked after the repair |
| 12-21, between 23:51 and 23:56 | other | `msvc-debug` | `heightfield` | `engine_npc_bench` | linked in a later build; no log between shows the object compiled |
| 12-22 00:30:41 | other | `msvc-no-ecs` | `heightfield` | `engine_content_class_bench`, `engine_events_bench` | both linked after the repair |
| the same build, after the repair | other | `msvc-no-ecs` | `collision_draw` | `engine_scene_collision_bench` | linked in a later build, the object compiled again |
| 12-22 01:12:15 | other | `msvc-minimal` | `heightfield` | `engine_content_class_bench` | linked after the repair |

- **`heightfield` was refused eight times**, in five builds of three trees and three presets, in the
  links of six different images. The whole night is ten refusals of three objects in the links of eight.
- **Every refused image linked at the next attempt a log shows.** Eight of the ten did so after the
  object had been compiled again, two without: `engine_audio_system_tests` in tree G and
  `engine_npc_bench`.
- **Tree C linked at the first try the two images tree G had refused**, and then refused tree G's third.
- **The object or its library was made earlier in the same build** in five of the six builds. The log
  of the sixth, the other tree's debug build, begins too late to say.

**What it ends: a state of a few images.** The refused images change from tree to tree, and one that a
tree refuses another links.

**What it does not do is separate the first two causes below.** Every image has an `.ilk` of its own,
so a bad incremental state may strike different images in different trees, and so may a linker fault
that needs no state.

**A reading, not a finding:** what fits everything seen is narrower than either. The incremental link,
taking in a member that changed or whose library was archived again, fails now and then for the links
running at that moment, and a link made afterwards passes. The fault would then be in the incremental
path and not in a state gone wrong beforehand, and linking whole would avoid it as it would the first
cause.

**What the logs cannot show** is whether any refused link was a whole link or its image's first. That
is the fact that would end the first cause. For 2026-11-21 and 2026-12-01 no build log was found among
the kept logs, so the images of those two nights are unknown.

## The images' creation times

An incremental link patches an image in place, so its creation time stays; an image made anew has a
new one, while its PDB keeps its own. Of 1,287 executables in eight debug and release folders of four
trees, thirteen were created more than two minutes after their PDB: ten of them within two minutes of
a repair, one at the link after the second refusal of 2026-12-21, and two release apps on the night
they became `/INCREMENTAL:NO`.

So **a refused link seems to leave no image**, and the next link of it is then a full one, by the
vendor's own list. The limits: no one has looked at a refused image (`found.json`'s `image_left`
will tell); Windows gives a file made again within about 15 s its old creation time (from secondary
sources), so thirteen is a floor, and the repair of 2026-11-21 05:58 shows none; and any failed link
may remove its image, so this says how the next attempt differs, not why the first failed.

## The causes, ranked

1. **The incremental link's own state: likely.** For it: whole objects; refusals of one
   source in several trees on one night; an image that links when linked again; and
   [the sward's build notes](grass-sward.md), where compiling the objects again was not enough for
   every image and clearing the `.ilk` files alone completed the links, in a tree with no compiler
   cache. Against it: nothing reproduces it, and most incremental links of the same library pass. An
   object refused again after the repair fits it only if another image, with its old state, met it
   then, as on 2026-12-21; the folders do not say which image it was.
2. **A linker fault that needs no incremental state: possible.** It fits the same folders, because
   every test link in these trees is incremental: they tell something fixed in what is linked from
   chance, and not the `.ilk` from the linker. This linker version has been on the machine since
   2026-06-02, five months before the first sighting (2026-11-02), so its arrival alone does not
   explain the start. The vendor's issue tracker was not searched. The sward's notes speak against it.
3. **A read that fails under load, or a filter driver (a real-time scan, an indexer) on a file just
   written: far behind.** Either would fall on files without regard to what they are. Here one 3 MB
   object is named 18 times in forty while a library of 163 MB and 70 members is named once, three
   trees refuse one source within half an hour, two of them as the same bytes, and an object equal to
   the refused one but for its time stamp is refused again minutes later.
   For it: refusals come while several large links run.
4. **A short write, or an archive racing its reader: ruled out for these forty** by the bytes.

A member that shares its file name with another object of the image is not it: of the seven sources of
trees E, G and I, only `protocol` and `rock` have a namesake.

LNK1107 is a separate fault, seen on one library (2026-11-14, refused twice), and unexplained; no
folder in the ten trees is of one.

## What would tell them apart

- **One refusal of a whole link** (`/INCREMENTAL:NO`, or an image linked for the first time) ends the
  first cause and leaves the second. `found.json` says so at the next refusal: `whole_link` true, or
  `linked_before` false unless its `.ilk` was left. `linked_before` `null` means that nothing could be
  told, and is not news. `image_left` true with `linked_alone` true is evidence against the first
  cause too, and so is an image refused with `image_left` false and then refused again.
- **The names of the refused images in independent trees do not**, though they were expected to. For
  2026-12-21 they are [found](#the-refused-images-by-the-build-logs-of-2026-12-21): different images,
  which ends a state of a few images and leaves both causes. For 2026-11-21 and 2026-12-01 they are
  owed: no build log of either night was found among the kept logs.
- **Tests linked `/INCREMENTAL:NO` in a busy tree for some weeks.** The first cause predicts no
  refusal, the second as many as before.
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
