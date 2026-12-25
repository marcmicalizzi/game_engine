# Licences, and what the check holds

[ADR-0014](../adr/0014-apache-2-license-and-dependency-policy.md) says what code may enter the
engine and promises a check. `tools/license-check.ps1` is that check, its rules are
`tools/lib/LicenseCheck.psm1`'s, and `tools/license-check.Tests.ps1` holds a case for each refusal
over trees it writes in a scratch directory. The record it reads is
[third_party/LICENSES.md](../../third_party/LICENSES.md).

It judges and never edits. It opens no source, fetches nothing, and decides no licence: it reads what
the record says of each one and compares that with ADR-0014's list. A file it cannot read, or a
section that is not in the shape described here, stops it with an error. Exit code 0 is clean and
anything else is not.

It runs in `tools/dev.ps1 lint`, as the CTest test `lint.licenses` in every preset (which `-Affected`
always selects), and in CI's documentation job, which has no build. `tools/lint.ps1` alone does not
run it.

## Dependencies

The record's first table is held to ADR-0014's list, to every `FetchContent_Declare` under `cmake/`
and in the `CMakeLists.txt` files, to every directory vendored under `third_party/`, and, given a
configured build tree (`-BuildDir`), to each fetched dependency's own licence file.

**Its first run found one dependency nobody had recorded** (2026-10-07, T20): Jolt Physics (v5.6.0,
MIT), downloaded by `cmake/EnginePhysics.cmake` since the physics capability landed and absent from
the record; its row is in now. Every other dependency's licence file agreed with its row, and SQLite's
amalgamation carries no licence file (the record says public domain, which its source header states).

## Ported sources

A port is a published file rewritten into an engine file, function by function, with its notice at
the head of the port. "Ported, not vendored" is held both ways to the list in
`tools/license-check.ps1`, and each listed file must hold a line of its work's notice (T86).

## Routines that follow a source

Smaller than a port: a routine or two of an engine source written after published code. The notice
stands in the record, once, instead of at the head of every file that has such a routine. That
section was read by nothing until T456, so a deleted notice or a routine that had moved would have
passed.

**The tag.** A credited routine carries, in the comment above it, one line of its own:

```cpp
// engine-credit: pcg-c
```

The name is the row's first cell up to its first comma or bracket, without quotation marks. The tag
exists because nothing else in these comments can be found by a machine. They were written for a
reader: some give the licence in full, some say that the credit is at another routine, and their line
breaks fall anywhere. Matching their words would tie the check to a phrasing, and matching an author's
name would catch every comment that cites a paper. The reason for one name in both places, and no
separate key, is that the row and the notice already use it.

| Refused | The message names |
|---|---|
| a tag whose work has no row | the file and line of the tag, and the routine under it |
| two rows of one name, or of names that differ by case alone | both lines of the record |
| a tag in a file its work's row does not name, or over a routine left out where the row names routines in that file | the same, and the row's line |
| the words `engine-credit`, or a near spelling, on a line that is not a tag: in a sentence, a string or a block comment, after code, beside a lint marker | the same; a tag that is not read would be a credit that is not checked |
| a tag with no code under it | the file and line of the tag |
| a row naming a file that is gone, or a routine its file's code no longer has | the row's line, the file, the routine |
| a row naming a file in which no comment carries the tag | the row's line and the file |
| a row naming a routine that no tag stands over, in a file that has others | the row's line, the file, the routine |
| a work whose licence asks that its notice be kept, with none under "The notices", or one that lost the licence's text or a copyright line the row gives | the row's line, the work and its files |
| a licence that ADR-0014 does not allow | the row's line and the licence |

Every licence on ADR-0014's list except public domain counts as asking for its notice. Two files are
credited in the record and carry no tag, because they are frozen references that are never edited:
`tools/license-check.ps1` lists them, and refuses an entry in that list that is no longer needed.

### A routine that is to be rewritten

A source may turn out to grant nothing for the lines that follow it: its file's own header reserves
all rights, say, whatever its repository's licence is. Or its terms cannot be read at all. Until the
routine is rewritten the tree still has it, and says so in three places, which the check holds to each
other and to the [roadmap](../roadmap.md):

- **The mark**, a comment line of its own above the routine, naming the roadmap row that rewrites it
  and why:

  ```cpp
  // engine-rewrite: R512 no terms for the paper's code could be read
  ```

- **A line of `tools/rewrite-exemptions.txt`**, `<file> <routine>: <row> <reason>`, so that every such
  routine is listed in one place, and a new one shows in review as a line added to a short file.
- **The record's mark**, where the routine's source has a row: the licence cell opens in bold and ends
  with the row's id, `**All rights reserved, to be rewritten (R511)**`. A routine whose source nobody
  could read the terms of has no row, since there is no licence to record.

| Refused | The message names |
|---|---|
| a mark whose row the roadmap does not have, or has as `done` or `deferred`, or in a state the roadmap does not define | the mark's file and line, the routine, the row and its state |
| a mark with no line in the list, or whose line names another row | the same, and the line to add or to mend |
| a line with no reason or not of that form, or a routine listed twice | the line |
| a line whose file or routine is gone, or whose routine carries the mark no longer | the line, to be removed |
| the words `engine-rewrite`, or a near spelling, on a line that is not a mark; a mark with no code under it | the file and line |
| a record's mark with no row, or a tagged routine of that work with no `engine-rewrite` mark by the same row | the record's line, or the tag's |

**What ends a mark is work, and never a date.** A mark that ran out by the clock would turn every
branch red on a day nobody chose, and would be answered by moving the date. So a mark passes while its
row is `open`, `in progress` or `blocked`, and in no other state. When the row is `done`, or is gone, a
mark that still stands is a routine somebody forgot, and that fails. A `deferred` row fails too: such a
routine is to be reworked, and putting its row off is a stay with no end, which is the owner's to grant
and not the check's.

A marked row of the record is held to its files, its routines and its tags like any other, so the
routine cannot drop out of sight. Its licence and its notice are not judged, because there is no grant
to judge. It does not fail the check: a red check on every branch until somebody rewrites the routine
would teach people to pass over it. Instead the last line of a clean run names the work and its files,
and counts the marked routines by row, every time. Without the mark, a cell that says all rights are
reserved is refused, even where it names an allowed licence as well. When a routine has been rewritten,
its mark, its line of the list, and its row and tags where it has them go in the same commit, and the
roadmap row is closed there.

### What it cannot see

- **A routine that follows a source and carries no tag.** Nothing mechanical tells such a routine from
  one written from an equation. Whoever writes after published code adds the tag, the row and the
  notice in the same commit, and whoever reviews a routine that cites code asks for them.
- **A routine whose comment says in words alone that it is to be rewritten.** Only the mark is read, so
  whoever writes the sentence writes the mark, the line and the roadmap row with it.
- **Whether a rewrite is one**: that the new lines were written from the method and not from the old
  code. The roadmap row says by whose hands it is made, and closing the row is a reader's judgement.
- **Whether the credit is true**: that the work, its licence and its copyright lines are as the row
  says. That was read at the source, on the date the row gives.
- **What a row that names a file alone covers.** Where it names routines, each has a tag of its own and
  each tag one of those routines. Where it names the file alone, as for the CPU mirrors and the copies
  of the small mixer, one tag anywhere in the file answers it, and a second that is lost is not missed.
- **Code outside the engine's sources**: it reads C and C++, shader, JavaScript, style, page, Luau and
  schema files under the layer directories, `tools/`, `tests/` and `templates/`. It does not read
  scripts (`.ps1`, `.psm1`, `.sh`, `.cmake`), `content/`, the top-level `schemas/`, or a folder named
  `third_party` or `build`.

A comment that cites a paper for its method, an equation or a figure takes no tag. Copyright does not
cover those, the citation is what is owed, and a tag there would be refused for want of a row.
