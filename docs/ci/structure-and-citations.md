# Ceilings for structure, and code-to-doc citations

Two checks that run under CTest in every preset, read files only, and take seconds (roadmap
[T81](../roadmap.md)). The first pins the size of the files every feature edits, the way a size
table pins a hot type's bytes and the frame budgets a pass's milliseconds; the second holds the
source comments that cite a page section to headings the page still has. Both come from the
2026-11-09 review of the engine: its "hub files" table (a dozen files that grow with every feature,
because the feature had no registration point to go through) and its finding A10 S3-1 (comments
citing headings that had gone). Neither judges content. The first makes "do not make it worse" a
failing test while the real refactors are planned; the second has to exist before any large page
is restructured, or the restructuring breaks the citations silently. A third rule of the same
documentation check shares the page because it guards the same way: the root README, the one page
no module owns, held to what the tree declares ([below](#the-root-readme-held-to-the-tree)).

## Ceilings for structure

`tools/structure-check.ps1` reads [`tools/structure-ceilings.json`](../../tools/structure-ceilings.json),
measures each hub it names, and fails naming every value over its ceiling. CTest runs it as
`structure_check` and its tests as `tools.structure_check` (registered by
`cmake/EngineStructureCheck.cmake`, which the top-level `CMakeLists.txt` includes last), and
`tools/dev.ps1 test -Affected` selects `structure_check` for every change, beside the lint and the
documentation check, through `tools/lib/Affected.psm1`'s list of the checks that always run: a
page that grows is documentation and reaches no module, and it can still pass its ceiling.

**A ceiling only goes down, and a branch never edits it.** A hub's **effective ceiling** is its
ceiling in `tools/structure-ceilings.json` plus the sum of the signed deltas that every file in
`tools/structure-raises/` gives its id. Three rules, each a failure with a sentence that says what to do:

- A value **over** its effective ceiling fails. Shrink the hub — split the function, move the
  section, give the feature a registration point of its own — or, if the growth is the change's
  point, record it in the branch's own raise file (below) and say why in the commit message.
- A value **under** its effective ceiling by more than `lower_after_percent` (2%, rounded down)
  fails too: the hub shrank, and the drop is recorded in the same change, so the slack a refactor
  leaves cannot let the growth back in. 2% is about 65 lines of `record_frame` and 19 KB of
  `renderer.md`, so an edit that moves a few lines either way records nothing; for a count under
  50 (the resolve's modules, the root's fields, `add_pass`) it is zero, so taking one away is
  recorded at once.
- A page the file neither names nor lists as unpinned is held to `page_default_bytes` (below).

**A branch records its moves in a file of its own.** The ceilings were first written as absolute
values that a branch raised by rebaselining them, and that does not compose: every branch of a
batch would rewrite the same lines of the same file and append to the same array, and every pair
of them would conflict at the stack. So an author runs

```powershell
pwsh tools/structure-check.ps1 -Raise <row> -Reason "<why>"
```

which writes or updates `tools/structure-raises/<row>.json` — `format`, `name`, `reason`, `date`,
`by` (`-By`, default the git user) and `deltas`, a signed integer per hub id, a page past the
default as `page:<path>` — from what the tree measures now: each delta is what the tree needs
beyond the ceiling and every other raise file. Run again, it accumulates into the same file (the
reason is kept unless a new one is given) and drops an entry that is back at zero, and the file
with its last entry. A file with a positive delta refuses without a reason, and a hand-written one
fails the check; a file of negative deltas only needs none. A delta that names no hub, or a page
that is named or unpinned, fails the check. The name is the row or a short name given on the
command line (letters, digits, `.`, `_`, `-`), compared ordinally like a hub path: `-Raise t81`
beside `T81.json` is refused on every host. Two branches that each grow `renderer.md`, each with
its own file, merge with no edit and no conflict — their bytes add and so do their deltas — and a
merge that lost one branch's file fails naming the hub. `tools/structure-check.Tests.ps1` holds
that property over a fixture: the base passes, each branch alone passes with its file, the two
together pass, and the merge with one file missing fails.

**The fold is the coordinator's.** `pwsh tools/structure-check.ps1 -Rebaseline`, after a merge
(or at a stack whose rows carry no raise files), sets every ceiling to its measured value, moves
each raise file's name, reason, date, who and deltas into the ceilings file's `rebaselines` with
the date, who, the commit and every old and new value, and deletes the files. It needs no reason
of its own when the files cover every raise, refuses without `-Reason "<why>"` while any value is
over its effective ceiling (a growth no branch recorded), refuses while a hub is not there, and
writes nothing when it refuses. A fold of no files and lowered ceilings only keeps no record. That
is the manner of `tools/frame-budget.ps1 -Rebaseline -Reason` (ADR-0018) at the merge, where a
raise is a sentence a reviewer reads.

**The batch's one line.** The coordinator runs, once, on the stacked tree:

```powershell
pwsh -NoProfile -File tools/structure-check.ps1 -Rebaseline -Reason "batch <n>: <the rows that grew the hubs without a raise file, and what for>"
```

`-Reason` is only needed while some row's growth carries no raise file (a batch whose rows predate
them); with every growth recorded, the fold is `pwsh tools/structure-check.ps1 -Rebaseline`.

**Unpinned pages.** `docs/roadmap.md` is neither pinned nor held to the default: it is the ledger,
it grows a row with every piece of work, and its diet is archiving done rows, which is a row of its
own. The ceilings file's `unpinned_pages` lists such pages, each with its reason, and the check does
not measure them; nothing else is off the table, and `AGENTS.md` and the large pages stay pinned to
the byte.

### How each thing is counted

The tree is clang-formatted, and every rule leans on that. Each is written so two people with the
same tree get the same number.

#### The formatter is pinned

`tools/dev.ps1 format` runs **clang-format 22** (`tools/lib/Format.psm1`; Visual Studio 2026's own,
`VC\Tools\Llvm\x64\bin`, which the script finds through the developer environment when PATH has
none) and refuses any other major with one line that names what it found and what to install,
because two majors lay a file out differently and a run with the wrong one rewraps files nobody
touched. Measured on 2026-11-18 over the 1,751 C++ files of the tree (`--dry-run`): 22.1.3 would
change 107, 19.1.5 (Visual Studio 2022's) 110, the 107 among them. So the drift that made `format`
"rewrap 106 files no row touched" was **not** the version: those files were committed unformatted
(71 of them on the two days before, by rows that format only their own files and some that did not),
and a pin alone does not put them back. What does is one tree-wide `tools/dev.ps1 format` with 22,
committed alone and last in a merge so that no branch carries it, by whoever makes the merge (roadmap
T184). Until then, format only the files you changed: `clang-format -i --style=file <files>` with
the pinned major.

| Measure | What counts | Why this rule |
|---|---|---|
| `function-lines` | The lines of one function's definition: from the first line at column 0 that names it (`Class::name` or `name`, not preceded by a letter, digit, `_`, `:` or `~`) followed by `(` and does not end in `;`, through the first line after it that is exactly `}`. | A definition at namespace scope closes at column 0 and nothing inside it does, so the first `}` alone on a line is its end; a declaration ends in `;`. No parsing of C++ needed, and a signature wrapped over lines counts from its first. |
| `function-matches` | Matches of the hub's regex in those lines (`\badd_pass\s*[(<]` for the frame's passes). | A pass added inline is the thing a frame-pass seam would have kept out. |
| `file-lines` | The file's lines: its newlines, plus one for a last line without one. | What an editor's line count says. |
| `shader-modules` | The distinct `.slang` sources named in every `engine_shaders(...)` call of every `CMakeLists.txt` under the layer directories, after `#` comments are dropped, whose file name matches the hub's wildcard (`visibility_resolve*.slang`), case and all. | Each source is one SPIR-V module the build compiles, so this is what the build produces and not a number someone typed. A call behind an `if()` counts: the declaration is the growth. |
| `schema-fields` | The lines between `struct <Name>` at column 0 and its `}` at column 0 that declare a field, `name: type`; `///` comments and blank lines do not count. | One field a line is the IDL's own layout (`schemas/README.md`). |
| `conditionals` | `#if` lines whose condition names a macro that starts with the prefix (`ENGINE_VIEW_`, `ENGINE_HOST_`), in one file or in every C and C++ source under a directory. `#ifdef`, `#ifndef` and `#elif` do not count. | The tree's capability macros are always defined, 0 or 1, and tested with `#if`; a capability wired in by hand adds one. |
| `page-bytes` | The page's bytes, with each CRLF counted as one byte. | A page's size is what a model reading it pays. |

### The same number on every machine

The check also runs in the Linux containers and on the GPU server, where nothing guarantees the
checkout's line endings or the file system's case rules. So every count is taken after CRLF is made
LF, and a path in the ceilings file is resolved one component at a time against the directory's
entries with an exact, case-sensitive comparison: on Windows `Main.cpp` would open `main.cpp` and on
Linux it would not, so on both the check says the hub is not there and how the tree spells it.
The pages walked are the same set docs-check walks (`build/`, `third_party/`, `.git/`, `.claude/`
and the other caches skipped by name; `content/samples/` skipped because it is downloaded).

### Pages

A page has its own ceiling when it is named in the file, and none when it is listed in
`unpinned_pages` (the roadmap, above); every other page is held to `page_default_bytes`, 100,000
bytes. Every page of 100 KB or more on 2026-11-09 but the roadmap is named (twelve, from
`renderer.md` at 956 KB down to `world.md` at 101 KB) and so is `AGENTS.md`, which every session
reads first; the largest unnamed page was `audio.md` at 94 KB, so every unnamed page passes today.
100 KB is a threshold and not a measurement: a page that grows past it carries a `page:<path>`
delta in its branch's raise file on top of the default, and becomes a named page at the next fold,
which is the moment someone should ask whether it should split (the review's A10-R1 proposes about
120 KB for a reference page). The default itself is never folded.

### What a contributor sees

```text
structure-check: 1 problem(s)
  renderer.record_frame.lines: 3301 lines, over its ceiling of 3255 (SceneRenderer::record_frame, systems/renderer/src/scene_renderer.cpp)

A hub over its ceiling grew: shrink it — split the function, move the section, give the
feature a registration point of its own — or, if the growth is the change's point, record it
in a file of the branch's own with
    pwsh tools/structure-check.ps1 -Raise <row> -Reason "<why>"
and commit tools/structure-raises/<row>.json, saying why in the commit message. A hub that
shrank is recorded the same way, with no reason needed. Never edit tools/structure-ceilings.json:
the coordinator folds the raise files into it after a merge (-Rebaseline).
```

A passing run prints each hub's value beside its effective ceiling, and the raises it carries, so
`pwsh tools/structure-check.ps1` is also how to read the table below on any tree.

### The hubs on 2026-11-09

Measured at T81's tip, on main 2d867dd2's code; the review's figures were taken at 6353fac0, whose
code is the same. `AGENTS.md` is this row's own bullet larger than main, and `docs/roadmap.md`
(296 KB) left the table when it was unpinned.

| Hub | Measure | Ceiling | The review's figure |
|---|---|---|---|
| `SceneRenderer::record_frame` | `function-lines`; `add_pass` matches | 3,255; 43 | 3,255; 43 |
| `systems/renderer/src/gpu_scene.cpp`, `gpu_scene.h` | `file-lines` | 6,595; 1,819 | 6,595; 1,819 |
| `apps/engine_view/main.cpp`; `run_view`; `run_offscreen` | `file-lines`; `function-lines` | 7,466; 3,166; 1,162 | 7,466; 3,166; 1,162 |
| The material resolve | `shader-modules`, `visibility_resolve*.slang` | 16 | 16 |
| `Scene` in `schemas/scene.schema` (version 11) | `schema-fields` | 20 | not counted |
| `#if ENGINE_VIEW_*`: `apps/engine_view/main.cpp`; the whole app with its tests | `conditionals` | 84; 146 | 84 (main.cpp) |
| `#if ENGINE_HOST_*` in `apps/engine_host/ops_methods.cpp` | `conditionals` | 65 | 65 |
| `renderer.md`, `apps.md`, `gfx.md`, `AGENTS.md` | `page-bytes` | see the file | 956 KB, 652 KB, 306 KB, 68 KB |
| `docs/roadmap.md` | unpinned | none | 296 KB |

The app-wide `#if ENGINE_VIEW_*` count is a second hub beside the review's: `main.cpp` holds 84 of
the 146, and a guard that moves into `walk.cpp` (16 today) is the same growth.

**What it costs.** About 2.5 s for the check over this tree and 10 s for its 49 tests (msvc-debug's
CTest, a shared machine with other agents building; 2026-11-09).

## Code-to-doc citations

`tools/docs-check.ps1`'s `citation` rule. A source comment that cites a page section by its heading
has to name a page that exists and a heading or bold lead-in on it, or the check fails with the file,
the line, the text and the nearest heading the page has:

```text
apps/engine_view/main.cpp:5718: [citation] "One clock" is not a heading or bold lead-in of docs/subsystems/renderer.md; the nearest is "One pipeline" (line 2146)
```

The nearest is the heading with the most words in common, which is a hint and not a fix: in that
example the text now lives under "One world clock, and the day's length".

**The forms recognised.**

- `(docs/subsystems/<page>.md, "<Heading>")`, and any other page path: `docs/ci/<page>.md`,
  `docs/experiments/<page>.md`, `AGENTS.md`. A path with a directory is the tree's, from its root,
  or failing that the citing file's directory's (`../../docs/...`).
- The short form, a bare name: `(<page>.md, "<Heading>")`. It is `docs/subsystems/<page>.md` when
  that exists, else the one page of that name in the tree; a name two pages share fails and asks
  for the directory.
- A list: `(<page>.md, "<One>", "<Two>")`, each text checked.
- Any of those wrapped over comment lines: each continuation line's comment leader (`//`, `///`,
  `#`, `--`, `*`, `;`) is dropped and the line joined, so `(gfx.md, "The` at the end of one line and
  `// HDR branches")` on the next is the citation "The HDR branches".

**The match.** The text and the page's headings and bold lead-ins are compared by GitHub's slug,
the one the link rule resolves anchors with: case, backticks, emphasis, link syntax and
punctuation do not count. A text resolves when its slug is a heading's or a bold lead-in's, or the
first whole words of one ("Normal cones" for "Normal cones fit to what is drawn"), and a heading's
enumerator may be left out ("Evaluation" for "C. Evaluation", "Streaming" for "4.3 Streaming"). A
bold lead-in is a line that starts, after an optional list marker or quote, with `**...**`. A
heading in a fenced block is not a heading. The first words are allowed because that is how the
tree cites: on 2026-11-09, more than 200 of the 2,700 citations named a heading by its first
words, almost always because the full heading would not fit a comment line, and a rule that
refused them would have asked for 200 edits that tell a reader nothing more.

**The files read.** Every file under the tree (the same directories skipped as for the links) whose
extension is `.c`, `.cc`, `.cpp`, `.h`, `.hpp`, `.inc`, `.slang`, `.schema`, `.ps1`, `.psm1`,
`.cmake`, `.sh`, `.js`, `.html`, `.css`, `.yml` or `.yaml`, and every `CMakeLists.txt`,
`Dockerfile` and `.gitignore`. Not a `.md`: a page links with Markdown, which the link rule checks.
Not JSON, which has no comments. A text must start with something other than a space, so two C++
string literals joined across a line (`"... (water.md, " "The banks)"`) are not read as one.

**What it does not check.** An anchor written in a comment (`renderer.md#shadows`, 11 in the tree
on 2026-11-09) and a plan section by number (`04 §4.3`): neither is this form, and the second has
its own rule in the plan pages' links.

**Listing the failures.** `pwsh tools/docs-check.ps1` prints every problem, one a line, and the
citation ones carry `[citation]`; so on a stacked tree where other rows added citations,
`pwsh tools/docs-check.ps1 | Select-String '\[citation\]'` lists them alone. A stale citation is
fixed in the comment, to the heading that now holds the text; when the text has gone from the
page, the comment cites the heading that holds the rule now, or loses the citation, and the page is
not edited to suit it.

**What it found, 2026-11-09.** About 2,700 citations (850 distinct page and text pairs) in about 820
files. 51 did not resolve, 39 distinct: headings renamed ("One clock", now "One world clock, and the day's
length"; gfx's "The surface's offers", now "The HDR branches and the surface's offers"), headings
folded into another ("Samplers" into "The material table: samplers and the UV transform"), a page
moved (`docs/subsystems/native-terrain-materials.md`, whose stochastic sampling is now a section of
`renderer.md`), and texts that had never been headings. Each was pointed at the heading that holds
the text now; T81's report lists them.

**What it costs.** The citation rule adds about 3 s to docs-check's run (about 8 s before, 11 s
after, on a shared machine), most of it reading the cited pages' headings; the scan looks for
`.md,` with a string search first, because one regex for the whole citation tried every position
of every word in every file and took four times as long.

## The root README held to the tree

`tools/docs-check.ps1`'s `readme` rule. The root `README.md` is the first page a stranger reads
and the one page no module owns, and it went stale without a sound twice: it said "nothing renders
yet" for nine days of Phase 1, and on 2026-11-30 its dated line read 2026-09-25 and its layout
table named three systems of fifteen. The rule held its shape (the layer directories, the
executables, the index links); since roadmap [T251](../roadmap.md) it also holds the two parts
that went stale.

**The layout table.** A row of it is a table row whose first cell is a layer directory in code
(`` `core/` `` to `` `game/` ``). In a row, every code span that is a bare name (letters, digits,
underscores) is a module, whatever it was meant as: a macro or a game module's name written bare
in a row fails as a name nothing declares, so a row says such a thing in prose or as a path. The
prose around a name (`` `gfx` (RHI and render graph) ``) and a code span that is a path or a
command (`` `game/sandbox_npc` ``, `` `engine-host --listen` ``) are not read. Every
module the tree declares is named in its directory's row, and every name in a row is a module
declared in that directory; the `apps/` row may name an app as well. Each failure names the module
and the row to change:

```text
README.md:33: [readme] module 'wind_field' (declared in domain/wind_field/CMakeLists.txt) is not named in the root README's layout row for domain/
README.md:34: [readme] the root README's layout row for systems/ names 'ghost', which no engine_module() declares
README.md:34: [readme] module 'sky' lives in domain/ but the root README's layout table names it in the row for systems/
```

**What it reads: the declarations, not `modules.json`.** The modules are the ones the subsystem
index's rule reads, the same table in the same run: each `engine_module(NAME <name> LAYER <layer>`
written in a `CMakeLists.txt` under a layer directory, at the directory it lives in, and a static
app under `apps/` (a directory with an `index.html` and no `CMakeLists.txt`: the browser shell). A
build's `build/<preset>/modules.json` is the graph of one configuration, and the check runs in
every one: `msvc-minimal` and the no-ECS presets configure fewer modules, so a rule that read it
would call a switched-off capability gone there, and a checkout with no build would give it nothing
to read. The row is the directory, not the `LAYER` argument, as in the subsystem index, because the
directory is what a reader sees: `deadwood_schemas` is declared `LAYER core` in `domain/deadwood/`
and is named in the `domain/` row. A schema library made by `engine_schema_library()` is declared
inside that helper, not in a `CMakeLists.txt` line the reader reads, so neither rule asks a page or
a name of it; its types are documented on its capability's page.

**The dated line.** The status paragraph's one-line summary, "as of YYYY-MM-DD" (the first such
date on the page), is no older than the newest date written in the phase ledger,
`docs/plan/10-roadmap-risks.md` §10.8, read from its `## 10.8` heading to the next `##` heading:
dates in ISO form, a date inside an inline link's target (`](...)`, a file's name) not counted; a
reference-style link's target and a bare URL are read as text. **Every ISO date under the heading
counts**, not only a note's own: the section has no one form a note leads with (the Actuals table
carries a clause's date mid-sentence in a cell, the rescale note ends its bold lead-in with
"(roadmap T10, 2026-11-19)"), so a rule that read only a lead form would miss the dates the table
records. The ledger records what happened, so a date in it is past when written; a planned date
belongs on the roadmap, and written here in ISO form it would ask the README for a line dated in
the future. The rule never compares a date with the day it runs, because a check that turns red
by the calendar alone fails a tree nobody changed. The rule cannot tell
whether the line says what the ledger says, which stays with whoever writes it (AGENTS.md: whoever
closes a phase or an exit clause updates it); it makes a ledger note newer than the line a failure
that names both dates and the ledger's line:

```text
README.md:5: [readme] the root README's dated line is as of 2026-09-25, older than the phase ledger's newest dated note, 2026-11-19 (docs/plan/10-roadmap-risks.md:178): read the ledger again and say what it says
```

A README with no dated line fails once the ledger holds a dated note, and a ledger with no
`## 10.8` heading (gone, renamed or renumbered; a bare `## 10.8` with nothing after the number is
read) fails and names the heading it looked for, since otherwise the rule would pass by finding
nothing to compare; a tree
with no ledger (a test's fixture) owes no dated line. It reads the same on Linux as on Windows:
line endings are dropped before a line is read, the paths it builds use forward slashes, and dates
are compared as integers, never as text in a culture's order. Its cases are in
`tools/docs-check.Tests.ps1`, under "the root README's layout table" and "the root README's dated
line".
